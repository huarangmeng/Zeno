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


_DIGEST_CACHE: dict[str, str] = {}


def digest(path: Path) -> str:
    key = str(path)
    cached = _DIGEST_CACHE.get(key)
    if cached is not None:
        return cached
    h = hashlib.sha256()
    with path.open("rb") as src:
        for block in iter(lambda: src.read(1024 * 1024), b""):
            h.update(block)
    value = h.hexdigest()
    _DIGEST_CACHE[key] = value
    return value


def safe_digest(path):
    try:
        target = Path(path)
        return digest(target) if target.is_file() else None
    except OSError:
        return None


def uncached_digest(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as src:
        for block in iter(lambda: src.read(1024 * 1024), b""):
            h.update(block)
    return h.hexdigest()


def safe_reason_text(text: str) -> str:
    # The protocol is line based and uses '|' as a field separator.
    return "".join(c if c not in "\r\n|" else "_" for c in text)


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


def output_problem(dest: Path, mode: str, prior):
    if dest.is_symlink():
        return "output-symlink"
    if not dest.exists():
        return "output-missing"
    if not dest.is_file():
        return "output-unreadable"
    if mode.endswith("bin") and not os.access(dest, os.X_OK):
        return "output-not-executable"
    try:
        if prior is not None and prior.get("digest") != digest(dest):
            return "output-modified"
    except OSError:
        return "output-unreadable"
    return "receipt-mismatch"


def input_change_reason(prior: dict, inputs, identity: str, target: str, mode: str,
                        compiler: str, clang: str, runtime: str) -> str:
    if prior.get("program_digest") != safe_digest(compiler):
        return "compiler-changed"
    if (prior.get("clang_path") != clang
            or prior.get("clang_digest") != (safe_digest(clang) if clang else None)):
        return "toolchain-changed"
    if (prior.get("runtime_path") != runtime
            or prior.get("runtime_digest") != (safe_digest(runtime) if runtime else None)):
        return "runtime-changed"
    if prior.get("target") != target:
        return "target-changed"
    if prior.get("mode") != mode:
        return "mode-changed"
    old_inputs = prior.get("inputs")
    if isinstance(old_inputs, list):
        try:
            old_map = {str(item[0]): item[1] for item in old_inputs if isinstance(item, list) and len(item) == 2}
            new_map = {str(k): v for k, v in inputs}
            for path in sorted(set(old_map) | set(new_map)):
                if path not in new_map:
                    return "input-removed|" + safe_reason_text(path)
                if path not in old_map:
                    return "input-added|" + safe_reason_text(path)
                if old_map[path] != new_map[path]:
                    kind = "input-changed"
                    if path.endswith("Zeno.toml"):
                        kind = "manifest-changed"
                    elif path.endswith("Zeno.lock"):
                        kind = "lockfile-changed"
                    return kind + "|" + safe_reason_text(path)
        except (TypeError, ValueError):
            pass
    if prior.get("identity") != identity:
        return "environment-changed"
    return "request-changed"


def receipt(action, cache, compiler, clang, runtime, target, mode, output, *sources):
    # A receipt only authenticates an existing output. Never copy executable
    # bytes from the cache or trust file times, and never cache failures.
    # A miss reports the first concrete difference after the 64 byte token.
    dest = Path(output)
    key = fingerprint([str(Path.cwd()), output])
    path = Path(cache) / "receipts-v1" / key
    identity = tool_identity(compiler, clang, runtime, target, mode)
    inputs = []
    seen = set()
    for source in sources:
        name = str(source)
        if name in seen:
            continue
        seen.add(name)
        inputs.append((name, digest(Path(name)) if Path(name).is_file() else None))
    request = fingerprint([key, identity, inputs])
    plan = Path(cache) / "links-v1" / request
    if action == "probe":
        prior = None
        reason = "receipt-missing"
        try:
            prior = json.loads(path.read_bytes())
            if not isinstance(prior, dict):
                prior = None
                reason = "receipt-corrupt"
        except FileNotFoundError:
            pass
        except (OSError, ValueError, RecursionError):
            prior = None
            reason = "receipt-corrupt"
        if prior is not None and prior.get("key") == request:
            try:
                if (dest.is_file() and not dest.is_symlink()
                        and (not mode.endswith("bin") or os.access(dest, os.X_OK))
                        and prior.get("digest") == digest(dest)):
                    return "hit"
            except OSError:
                pass
            can_relink = (mode.startswith("dev-") and mode.endswith("-bin")
                          and not dest.is_symlink())
            if can_relink and prior.get("plan") and prior["plan"] == safe_digest(plan):
                try:
                    if relink(Path(cache), plan, clang, target, dest, runtime):
                        prior["digest"] = uncached_digest(dest)
                        atomic_write(path, json.dumps(prior).encode())
                        return "relinked"
                    reason = "relink-failed"
                except (OSError, ValueError, RecursionError, subprocess.CalledProcessError):
                    reason = "relink-failed"
            elif can_relink and not dest.exists():
                reason = "output-missing|relink-unavailable"
            else:
                reason = output_problem(dest, mode, prior)
        elif prior is None:
            reason = "receipt-missing" if reason == "receipt-missing" else reason
        else:
            reason = input_change_reason(
                prior, inputs, identity, target, mode, compiler, clang, runtime)
        return request + "\n" + reason
    if action == request and dest.is_file() and not dest.is_symlink():
        data = dict(
            key=request,
            digest=digest(dest),
            identity=identity,
            inputs=[[name, value] for name, value in inputs],
            target=target,
            mode=mode,
            program_digest=safe_digest(compiler),
            clang_path=clang,
            clang_digest=safe_digest(clang) if clang else None,
            runtime_path=runtime,
            runtime_digest=safe_digest(runtime) if runtime else None,
        )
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
    if not isinstance(keys, list) or not 1 <= len(keys) <= 64:
        return False
    flags = ["-O0"]
    if target:
        flags.append("--target=" + target)
    flags.extend(["-o", str(dest)])
    if runtime:
        flags.append(runtime)
    flags.append("-pthread")
    if "linux" in target:
        flags.extend(["-ldl", "-lm"])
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


def probe_units(cache_dir, compiler, clang, unit_count, *rest):
    # Format: <flags...> -- <unitContentHash0> <unitContentHash1> ...
    sep = rest.index("--")
    flags = rest[:sep]
    hashes = rest[sep + 1:]
    cache = Path(cache_dir) if cache_dir else None
    try:
        identity = tool_identity(compiler, clang, "", flags, ["dev-unit-v2", int(unit_count)])
    except OSError:
        identity = ""
        cache = None
    lines = []
    for index, content_hash in enumerate(hashes):
        key = fingerprint([identity, index, content_hash]) if identity else ""
        ok = False
        if cache and len(key) == 64:
            try:
                blob = (cache / "objects-v1" / key).read_bytes()
                if (len(blob) > 64
                        and blob[:64] == hashlib.sha256(key.encode() + blob[64:]).hexdigest().encode()):
                    ok = True
            except OSError:
                pass
        lines.append(("1\t" if ok else "0\t") + key)
    return "\n".join(lines)


def probe_objects(cache_dir, *keys):
    cache = Path(cache_dir) if cache_dir else None
    lines = []
    for key in keys:
        ok = False
        if (cache and isinstance(key, str) and len(key) == 64
                and all(c in "0123456789abcdef" for c in key)):
            try:
                blob = (cache / "objects-v1" / key).read_bytes()
                if (len(blob) > 64
                        and blob[:64] == hashlib.sha256(key.encode() + blob[64:]).hexdigest().encode()):
                    ok = True
            except OSError:
                pass
        lines.append("1" if ok else "0")
    return "\n".join(lines)


def codegen_units(cache_dir, compiler, request, jobs, clang, manifest_path, *args):
    """Compile only dirty native codegen units in parallel, restore cached units, and link."""
    from concurrent.futures import ThreadPoolExecutor

    cache = Path(cache_dir) if cache_dir else None
    output = args.index("-o")
    flags = args[:output]
    output_path = Path(args[output + 1])
    rows = []
    for line in Path(manifest_path).read_text().splitlines():
        if not line:
            continue
        parts = line.split("\t")
        if parts[0] == "HIT" and len(parts) == 2:
            rows.append(("HIT", parts[1], ""))
        elif parts[0] == "MISS" and len(parts) == 3:
            rows.append(("MISS", parts[1], parts[2]))
        else:
            raise ValueError("invalid unit manifest row")
    count = len(rows)
    workers = min(count, int(jobs) or min(8, os.cpu_count() or 1)) or 1
    output_path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output_path.parent) as tmp:
        begin = time.monotonic_ns()

        def build_unit(index):
            kind, key, ir_path = rows[index]
            obj = Path(tmp) / f"unit{index}.o"
            if kind == "HIT" and cache and restore_object(cache, key, obj):
                return obj, key, True
            if not ir_path:
                raise ValueError("missing ir path for unit")
            subprocess.run([clang, "-x", "ir", ir_path, *flags, "-c", "-o", obj],
                           check=True, stderr=subprocess.PIPE)
            if cache and len(key) == 64:
                try:
                    data = obj.read_bytes()
                    checksum = hashlib.sha256(key.encode() + data).hexdigest().encode()
                    atomic_write(cache / "objects-v1" / key, checksum + data)
                except OSError:
                    pass
            return obj, key, False

        with ThreadPoolExecutor(workers) as pool:
            groups = list(pool.map(build_unit, range(count)))
        objects, keys, hits = zip(*groups)
        compiled = time.monotonic_ns()
        subprocess.run([clang, *objects, *args], check=True, stderr=subprocess.PIPE)
        linked = time.monotonic_ns()
        if cache and len(request) == 64:
            plan = dict(objects=list(keys), link=fingerprint([clang, *args]))
            try:
                atomic_write(cache / "links-v1" / request, json.dumps(plan).encode())
            except OSError:
                pass
        return (f"zeno toolchain objects={count - sum(hits)} links=1 "
                f"reused={sum(hits)} compile_ns={compiled - begin} "
                f"link_ns={linked - compiled}")


if __name__ == "__main__":
    try:
        if sys.argv[1] == "check":
            sys.stdout.write(check_facts(*sys.argv[2:]))
        elif sys.argv[1] == "codegen":
            sys.stdout.write(codegen(*sys.argv[2:]))
        elif sys.argv[1] == "probe-objects":
            sys.stdout.write(probe_objects(*sys.argv[2:]))
        elif sys.argv[1] == "probe-units":
            sys.stdout.write(probe_units(*sys.argv[2:]))
        elif sys.argv[1] == "codegen-units":
            sys.stdout.write(codegen_units(*sys.argv[2:]))
        else:
            sys.stdout.write(receipt(*sys.argv[1:]))
    except subprocess.CalledProcessError as exc:
        if exc.stderr:
            sys.stderr.buffer.write(exc.stderr)
        sys.exit(exc.returncode)
    except (OSError, ValueError):
        # Unavailable tool, unreadable input or unwritable cache: fail open.
        sys.exit(1)
