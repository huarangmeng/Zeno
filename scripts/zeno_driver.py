"""Optional host-side file and process operations for the Zeno build driver.

Installed next to the compiler. The compiler supplies the resolved input set.
No project code, third party dependencies or shell command strings are loaded.
"""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time
import tempfile


def digest(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as src:
        for block in iter(lambda: src.read(1024 * 1024), b""):
            h.update(block)
    return h.hexdigest()


def fingerprint(data) -> str:
    return hashlib.sha256(json.dumps(data, sort_keys=True).encode()).hexdigest()


def atomic_write(path: Path, data: bytes):
    path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as tmp:
        staging = Path(tmp.name)
        try:
            tmp.write(data)
            tmp.close()
            os.replace(staging, path)
        finally:
            staging.unlink(missing_ok=True)


def executable(name: str) -> Path:
    found = shutil.which(name)
    if not found:
        raise FileNotFoundError(name)
    return Path(found).resolve()


def tool_identity(compiler, clang, runtime, target, mode):
    # Include the environment affecting tool search, target defaults and linking.
    env = {k: v for k, v in os.environ.items() if k.startswith((
        "ZENO_", "LLVM_", "CLANG_", "CCC_", "DYLD_", "LD_", "LIBRARY_", "MACOSX_",
        "IPHONEOS_", "SDKROOT", "DEVELOPER_DIR", "PATH", "COMPILER_PATH", "LDFLAGS",
    ))}
    tools = [Path(__file__), executable(compiler)]
    if clang:
        tools.append(executable(clang))
        if shutil.which("ld"):
            tools.append(executable("ld"))
    if runtime:
        tools.append(Path(runtime))
    return fingerprint([1, sys.platform, target, mode, env, clang, runtime,
                        [(str(p), digest(p)) for p in tools]])


def receipt(action, cache, compiler, clang, runtime, target, mode, output, *sources):
    # A receipt only authenticates an existing output. Never copy executable
    # bytes from the cache or trust file times, and never cache failures.
    dest = Path(output)
    key = fingerprint([str(Path.cwd()), output])
    path = Path(cache) / "receipts-v1" / key
    identity = tool_identity(compiler, clang, runtime, target, mode)
    inputs = [(s, digest(Path(s)) if Path(s).is_file() else None) for s in sources]
    request = fingerprint([key, identity, inputs])
    if action == "probe":
        try:
            prior = json.loads(path.read_bytes())
            if (isinstance(prior, dict) and prior.get("key") == request
                    and dest.is_file() and not dest.is_symlink()
                    and (not mode.endswith("bin") or os.access(dest, os.X_OK))
                    and prior.get("digest") == digest(dest)):
                return "hit"
        except (OSError, ValueError, RecursionError):
            pass
        return request
    if action == request and dest.is_file() and not dest.is_symlink():
        data = dict(key=request, digest=digest(dest))
        atomic_write(path, json.dumps(data).encode())
    return ""


def codegen(jobs, clang, *args):
    """Partition only final Dev executables. Never export split objects as a library."""
    from concurrent.futures import ThreadPoolExecutor

    count = int(jobs) or min(8, os.cpu_count() or 1)
    split = Path(shutil.which(clang) or clang).absolute().with_name("llvm-split")

    def single():
        subprocess.run([clang, *args], check=True)
        return "zeno toolchain objects=1 links=1"

    if (count == 1 or not split.is_file() or args[:2] != ("-x", "ir")
            or args[3:5] != ("-x", "none") or "-c" in args or "-O0" not in args):
        return single()
    # The CLI supplies exactly one IR input followed by target options, -o and libraries.
    output = args.index("-o", 5)
    flags = args[5:output]
    try:
        with tempfile.TemporaryDirectory(dir=Path(args[output + 1]).parent) as tmp:
            prefix = str(Path(tmp) / "part")
            begin = time.monotonic_ns()
            subprocess.run([split, "-j", str(count), args[2], "-o", prefix],
                           check=True, stderr=subprocess.PIPE)
            divided = time.monotonic_ns()

            def compile_group(index):
                source = prefix + str(index)
                obj = source + ".o"
                subprocess.run([clang, "-x", "ir", source, *flags, "-c", "-o", obj],
                               check=True, stderr=subprocess.PIPE)
                return obj

            with ThreadPoolExecutor(count) as pool:
                # map preserves partition order even if jobs finish out of order.
                objects = list(pool.map(compile_group, range(count)))
            compiled = time.monotonic_ns()
            subprocess.run([clang, *objects, *args[5:]], check=True, stderr=subprocess.PIPE)
            linked = time.monotonic_ns()
            return (f"zeno toolchain objects={count} links=1 split_ns={divided - begin} "
                    f"compile_ns={compiled - divided} link_ns={linked - compiled}")
    except (OSError, subprocess.CalledProcessError):
        # Unsupported split tool, target, visibility or memory budget. The original
        # invocation is authoritative and supplies the actual toolchain diagnostic.
        return single()


if __name__ == "__main__":
    try:
        if sys.argv[1] == "codegen":
            sys.stdout.write(codegen(*sys.argv[2:]))
        else:
            sys.stdout.write(receipt(*sys.argv[1:]))
    except subprocess.CalledProcessError as exc:
        sys.exit(exc.returncode)
    except (OSError, ValueError):
        # Unavailable tool, unreadable input or unwritable cache: fail open.
        sys.exit(1)
