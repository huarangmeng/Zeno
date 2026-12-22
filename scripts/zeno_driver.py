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
        split = Path(shutil.which(clang)).absolute().with_name("llvm-split")
        if split.is_file():
            tools.append(split)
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
    plan = Path(cache) / "links-v1" / request
    if action == "probe":
        try:
            prior = json.loads(path.read_bytes())
            if (isinstance(prior, dict) and prior.get("key") == request
                    and dest.is_file() and not dest.is_symlink()
                    and (not mode.endswith("bin") or os.access(dest, os.X_OK))
                    and prior.get("digest") == digest(dest)):
                return "hit"
            if (isinstance(prior, dict) and prior.get("key") == request
                    and mode.startswith("dev-") and mode.endswith("-bin")
                    and not dest.exists() and not dest.is_symlink()
                    and prior.get("plan") and prior["plan"] == digest(plan)):
                if relink(Path(cache), plan, clang, target, dest, runtime):
                    prior["digest"] = digest(dest)
                    atomic_write(path, json.dumps(prior).encode())
                    return "relinked"
        except (OSError, ValueError, RecursionError, subprocess.CalledProcessError):
            pass
        return request
    if action == request and dest.is_file() and not dest.is_symlink():
        data = dict(key=request, digest=digest(dest))
        if plan.is_file():
            data["plan"] = digest(plan)
        atomic_write(path, json.dumps(data).encode())
    return ""


def check_facts(cache, compiler, action, ranges, facts, count, *inputs):
    """Hash declarations and unhandled code in full. Mask only AST body spans."""
    count = int(count)
    if not 0 < count <= len(inputs):
        return ""
    modules = inputs[-count:]
    extra = inputs[:-count]
    paths = set(modules)
    context = [(s, digest(Path(s)) if Path(s).is_file() else None)
               for s in extra if s not in paths]
    identity = tool_identity(compiler, "", "", "", "check-v1")
    by_module = [[] for _ in modules]
    for row in ranges.splitlines():
        fn, module, start, end = map(int, row.split(","))
        if not 0 <= module < count:
            return ""
        by_module[module].append((start, end, str(fn)))

    bodies = {}
    for path, spans in zip(modules, by_module):
        data = Path(path).read_bytes()
        offset = 0
        parts = []
        for start, end, fn in sorted(spans):
            if not offset <= start < end <= len(data) or fn in bodies:
                return ""
            # The compiler, not a lexer or regex in the driver, supplies the exact
            # range. Never mask a declaration if span conventions change.
            if data[start:start + 1] != b"{" or data[end - 1:end] != b"}":
                return ""
            parts.extend([hashlib.sha256(data[offset:start]).hexdigest(), fn])
            bodies[fn] = hashlib.sha256(data[start:end]).hexdigest()
            offset = end
        context.append((path, parts, hashlib.sha256(data[offset:]).hexdigest()))

    key = fingerprint([str(Path.cwd()), identity, context])
    path = Path(cache) / "checks-v1" / key
    request = fingerprint([key, bodies])
    if action == "probe":
        try:
            data = json.loads(path.read_bytes())
            if (not isinstance(data, dict) or not isinstance(data.get("rows"), dict)
                    or data.get("digest") != fingerprint([key, data["rows"]])):
                return request
            rows = []
            for fn, body in bodies.items():
                row = data["rows"].get(fn)
                if not isinstance(row, list) or len(row) < 2 or row[0] != body:
                    continue
                if all(type(n) is int and 0 <= n < 2**32 for n in row[1:]):
                    rows.append(",".join([fn, *map(str, row[1:])]))
            return request + "\n".join(rows)
        except (OSError, ValueError, RecursionError):
            return request
    if action == request:
        rows = {}
        for row in facts.splitlines():
            fn, *values = row.split(",")
            if fn in bodies:
                rows[fn] = [bodies[fn], *map(int, values)]
        data = dict(rows=rows, digest=fingerprint([key, rows]))
        atomic_write(path, json.dumps(data).encode())
    return ""


def restore_object(cache, key, obj):
    # Authenticate both the partition key and payload before exposing any bytes
    # to the linker. Materialize under a private temporary directory for this run.
    if not isinstance(key, str) or len(key) != 64 or any(c not in "0123456789abcdef" for c in key):
        return False
    try:
        blob = (cache / "objects-v1" / key).read_bytes()
        if len(blob) <= 64 or blob[:64] != hashlib.sha256(key.encode() + blob[64:]).hexdigest().encode():
            return False
        obj.write_bytes(blob[64:])
        return True
    except OSError:
        return False


def relink(cache, plan, clang, target, dest, runtime):
    # Reconstruct arguments from the new request. Cached data is never argv.
    info = json.loads(plan.read_bytes())
    if not isinstance(info, dict):
        return False
    keys = info.get("objects")
    if not isinstance(keys, list) or not 1 <= len(keys) <= 32:
        return False
    flags = ["-O0"]
    if target:
        flags.append("--target=" + target)
    flags.extend(["-o", str(dest)])
    if runtime:
        flags.append(runtime)
    flags.append("-pthread")
    if info.get("link") != fingerprint([clang, *flags]):
        return False
    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dest.parent) as tmp:
        objects = [Path(tmp) / f"part{i}.o" for i in range(len(keys))]
        for key, obj in zip(keys, objects):
            if not restore_object(cache, key, obj):
                return False
        subprocess.run([clang, *objects, *flags], check=True, stderr=subprocess.PIPE)
    return True


def codegen(cache_dir, compiler, request, jobs, clang, *args):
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
    cache = Path(cache_dir) if cache_dir else None
    try:
        # Only bitcode and code generation inputs affect the object. Link-only
        # changes invalidate the final receipt without invalidating every group.
        identity = tool_identity(compiler, clang, "", flags, ["dev-object", count])
    except OSError:
        cache = None
        identity = ""
    try:
        with tempfile.TemporaryDirectory(dir=Path(args[output + 1]).parent) as tmp:
            prefix = str(Path(tmp) / "part")
            begin = time.monotonic_ns()
            subprocess.run([split, "-j", str(count), args[2], "-o", prefix],
                           check=True, stderr=subprocess.PIPE)
            divided = time.monotonic_ns()

            def compile_group(index):
                source = Path(prefix + str(index))
                obj = source.with_suffix(".o")
                key = fingerprint([identity, index, digest(source)])
                if cache and restore_object(cache, key, obj):
                    return obj, key, True
                subprocess.run([clang, "-x", "ir", source, *flags, "-c", "-o", obj],
                               check=True, stderr=subprocess.PIPE)
                if cache:
                    try:
                        data = obj.read_bytes()
                        checksum = hashlib.sha256(key.encode() + data).hexdigest().encode()
                        atomic_write(cache / "objects-v1" / key, checksum + data)
                    except OSError:
                        pass
                return obj, key, False

            with ThreadPoolExecutor(count) as pool:
                # map preserves partition order even if jobs finish out of order.
                groups = list(pool.map(compile_group, range(count)))
            objects, keys, hits = zip(*groups)
            compiled = time.monotonic_ns()
            subprocess.run([clang, *objects, *args[5:]], check=True, stderr=subprocess.PIPE)
            linked = time.monotonic_ns()
            if cache and len(request) == 64:
                plan = dict(objects=keys, link=fingerprint([clang, *args[5:]]))
                try:
                    atomic_write(cache / "links-v1" / request, json.dumps(plan).encode())
                except OSError:
                    pass
            return (f"zeno toolchain objects={count - sum(hits)} links=1 "
                    f"reused={sum(hits)} split_ns={divided - begin} "
                    f"compile_ns={compiled - divided} link_ns={linked - compiled}")
    except (OSError, subprocess.CalledProcessError):
        # Unsupported split tool, target, visibility or memory budget. The original
        # invocation is authoritative and supplies the actual toolchain diagnostic.
        return single()


if __name__ == "__main__":
    try:
        if sys.argv[1] == "check":
            sys.stdout.write(check_facts(*sys.argv[2:]))
        elif sys.argv[1] == "codegen":
            sys.stdout.write(codegen(*sys.argv[2:]))
        else:
            sys.stdout.write(receipt(*sys.argv[1:]))
    except subprocess.CalledProcessError as exc:
        sys.exit(exc.returncode)
    except (OSError, ValueError):
        # Unavailable tool, unreadable input or unwritable cache: fail open.
        sys.exit(1)
