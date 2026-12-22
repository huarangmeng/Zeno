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
import sys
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


if __name__ == "__main__":
    try:
        sys.stdout.write(receipt(*sys.argv[1:]))
    except (OSError, ValueError):
        # Unavailable tool, unreadable input or unwritable cache: fail open.
        sys.exit(1)
