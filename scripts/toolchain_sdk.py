"""Build a relocatable host SDK (layout = 2) and measure cold builds (Python standard library)."""
import argparse
import hashlib
import json
import os
import platform
import re
import shutil
import stat
import statistics
import struct
import subprocess
import sys
import tarfile
import tempfile
import time
from pathlib import Path


PACKAGES = ("core", "runtime", "alloc", "std")
HOSTS = {
    ("Darwin", "arm64"): "aarch64-apple-darwin",
    ("Linux", "x86_64"): "x86_64-unknown-linux-gnu",
    ("Linux", "aarch64"): "aarch64-unknown-linux-gnu",
    ("Windows", "AMD64"): "x86_64-pc-windows-gnu",
}
GENERIC = """use std.io
struct Entry { value: U64 }
struct OwnedEntry { value: Shared<I32> }
pub fun main() {
    var entries = Vec::<Entry>.withCapacity(1)
    entries.push(Entry { value: 41 })
    entries.push(Entry { value: 42 })
    let owner = Shared.new(7)
    if entries.at(0).value == 41 && entries.at(1).value == 42 {
        var owned = Vec::<OwnedEntry>.withCapacity(1)
        owned.push(OwnedEntry { value: owner.clone() })
        owned.push(OwnedEntry { value: owner.clone() })
        if Shared::<I32>.strongCount(owner) != 3 { return }
    } else { return }
    if Shared::<I32>.strongCount(owner) == 1 { io.println("sdk-ok") }
}
"""


def invoke(argv, work, env):
    subprocess.run([str(x) for x in argv], cwd=work, env=env, check=True, stdout=sys.stderr)


def build(exe, project, work, release, source, export=False, base_env=None):
    cache = work / "cache"
    if cache.exists():
        raise ValueError(f"benchmark requires an empty cache: {cache}")
    work.mkdir(parents=True, exist_ok=True)
    env = dict(
        os.environ if base_env is None else base_env,
        ZENO_STDLIB_FROM_SOURCE="1" if source else "0",
        ZENO_EXPORT_TEMPLATES="1" if export else "0",
        ZENO_DAEMON_NESTED="1",
    )
    stats = work / "stats.json"
    binary = work / ("program.exe" if platform.system() == "Windows" else "program")
    env["ZENO_STATS_JSON"] = str(stats)
    start = time.perf_counter_ns()
    invoke(
        [exe, "build", project, *(["--release"] if release else []), "--cache-dir", cache, "-o", binary],
        work,
        env,
    )
    elapsed = time.perf_counter_ns() - start
    return elapsed, json.loads(stats.read_text()), binary


# ---------------------------------------------------------------------------
# Minimal authenticated chunk readers for ZPKI v3 & ZPKV v1 so SDK packing
# copies ONLY portable variants + referenced blobs (zero orphans, zero .irh).
# ---------------------------------------------------------------------------

def _read_uvar(buf: bytes, pos: int):
    val = 0
    shift = 0
    while True:
        b = buf[pos]
        pos += 1
        val |= (b & 0x7F) << shift
        if (b & 0x80) == 0:
            return val, pos
        shift += 7


def _read_digest_text(buf: bytes, pos: int):
    tag = buf[pos]
    pos += 1
    if tag == 0:
        return "", pos
    if tag == 1:
        w0, w1 = struct.unpack_from("<QQ", buf, pos)
        return f"{w0:016x}{w1:016x}", pos + 16
    if tag == 2:
        w0, w1, w2, w3 = struct.unpack_from("<QQQQ", buf, pos)
        return f"{w0:016x}{w1:016x}{w2:016x}{w3:016x}", pos + 32
    n, pos = _read_uvar(buf, pos)
    return buf[pos : pos + n].decode("utf-8"), pos + n


def _open_chunk(raw: bytes, expected_magic: bytes, expected_ver: int) -> bytes:
    if len(raw) < 48:
        raise ValueError("truncated chunk")
    magic = raw[0:4]
    ver, _flags, plen, _rc = struct.unpack_from("<HHII", raw, 4)
    if magic != expected_magic or ver != expected_ver or 48 + plen != len(raw):
        raise ValueError(f"unexpected chunk header {magic!r} v{ver}")
    return raw[48:]


def _decode_zpki_v3(raw: bytes):
    payload = _open_chunk(raw, b"ZPKI", 3)
    pos = 0
    sem_hash, pos = _read_digest_text(payload, pos)
    tmpl_hash, pos = _read_digest_text(payload, pos)
    iface_fp, pos = _read_digest_text(payload, pos)
    return sem_hash, tmpl_hash, iface_fp


def _decode_zpkv_v1(raw: bytes):
    payload = _open_chunk(raw, b"ZPKV", 1)
    pos = 0
    # StrPool: count(uvar) + slab_len(uvar) + count*len(uvar) + slab bytes
    s_count, pos = _read_uvar(payload, pos)
    slab_len, pos = _read_uvar(payload, pos)
    for _ in range(s_count):
        _, pos = _read_uvar(payload, pos)
    pos += slab_len
    # Body: pkgName(uvar), semHash, tmplHash, ifaceFp, releaseMode(u8), compileTag(uvar),
    #       clangDigest, llvmMajor(uvar), isPortable(u8), objKeys[count]
    _pkg_id, pos = _read_uvar(payload, pos)
    sem_hash, pos = _read_digest_text(payload, pos)
    tmpl_hash, pos = _read_digest_text(payload, pos)
    _iface_fp, pos = _read_digest_text(payload, pos)
    _rel = payload[pos] != 0
    pos += 1
    _ctag, pos = _read_uvar(payload, pos)
    _clang, pos = _read_digest_text(payload, pos)
    _llvm, pos = _read_uvar(payload, pos)
    is_portable = payload[pos] != 0
    pos += 1
    ok_count, pos = _read_uvar(payload, pos)
    obj_keys = []
    for _ in range(ok_count):
        k, pos = _read_digest_text(payload, pos)
        obj_keys.append(k)
    return is_portable, sem_hash, tmpl_hash, obj_keys


def _copy_clean_zpkg(store: Path, package: Path, with_objects: bool):
    sem_hashes = set()
    tmpl_hashes = set()
    obj_keys = set()

    idx_src = store / "artifact/idx"
    idx_dst = package / "artifact/idx"
    if idx_src.is_dir():
        idx_dst.mkdir(parents=True, exist_ok=True)
        for p in sorted(idx_src.glob("*.zpi")):
            sem_h, tmpl_h, _ = _decode_zpki_v3(p.read_bytes())
            if sem_h:
                sem_hashes.add(sem_h)
            if tmpl_h:
                tmpl_hashes.add(tmpl_h)
            shutil.copy2(p, idx_dst / p.name)

    if with_objects:
        var_src = store / "artifact/var"
        var_dst = package / "artifact/var"
        if var_src.is_dir():
            var_dst.mkdir(parents=True, exist_ok=True)
            for p in sorted(var_src.glob("*.zpv")):
                is_portable, sem_h, tmpl_h, keys = _decode_zpkv_v1(p.read_bytes())
                if not is_portable:
                    continue
                if sem_h:
                    sem_hashes.add(sem_h)
                if tmpl_h:
                    tmpl_hashes.add(tmpl_h)
                obj_keys.update(keys)
                shutil.copy2(p, var_dst / p.name)

    if not sem_hashes:
        raise RuntimeError(f"no semantic artifact found in {store}")

    for sem_h in sorted(sem_hashes):
        src_blob = store / "artifact/blk" / sem_h[:2] / f"{sem_h}.zpa"
        dst_blob = package / "artifact/blk" / sem_h[:2] / f"{sem_h}.zpa"
        dst_blob.parent.mkdir(parents=True, exist_ok=True)
        if not dst_blob.exists():
            shutil.copy2(src_blob, dst_blob)

    for tmpl_h in sorted(tmpl_hashes):
        src_blob = store / "artifact/blk" / tmpl_h[:2] / f"{tmpl_h}.zpt"
        dst_blob = package / "artifact/blk" / tmpl_h[:2] / f"{tmpl_h}.zpt"
        dst_blob.parent.mkdir(parents=True, exist_ok=True)
        if not dst_blob.exists():
            shutil.copy2(src_blob, dst_blob)

    if with_objects and obj_keys:
        obj_dst_dir = package / "objects"
        obj_dst_dir.mkdir(parents=True, exist_ok=True)
        for k in sorted(obj_keys):
            dst_flat = obj_dst_dir / f"{k}.zobj"
            if dst_flat.exists():
                continue
            src_sharded = store / "objects" / k[:2] / f"{k}.zobj"
            src_flat = store / "objects" / f"{k}.zobj"
            if src_sharded.is_file():
                shutil.copy2(src_sharded, dst_flat)
            elif src_flat.is_file():
                shutil.copy2(src_flat, dst_flat)
            else:
                raise RuntimeError(f"missing referenced object blob {k} in {store}")


def _detect_clang_major(env) -> int:
    clang = env.get("ZENO_LLVM_CLANG") or ""
    if not clang:
        for cand in (
            "/opt/homebrew/opt/llvm@23/bin/clang",
            "/opt/homebrew/opt/llvm/bin/clang",
            "/usr/local/opt/llvm@23/bin/clang",
        ):
            if Path(cand).is_file():
                clang = cand
                break
    if not clang:
        clang = "clang"
    try:
        out = subprocess.check_output([clang, "--version"], env=env, text=True, stderr=subprocess.STDOUT)
        m = re.search(r"version\s+(\d+)", out)
        if m:
            return int(m.group(1))
    except Exception:
        pass
    return 23


def _detect_git_commit() -> str:
    try:
        rev = subprocess.check_output(
            ["git", "rev-parse", "HEAD"], cwd=Path(__file__).resolve().parents[1], text=True
        ).strip()
        if re.fullmatch(r"[0-9a-f]{40}", rev):
            return rev
    except Exception:
        pass
    return "unknown"


def _create_clean_tarball(sdk_dir: Path, archive_path: Path):
    archive_path = archive_path.resolve()
    archive_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_archive = archive_path.with_suffix(archive_path.suffix + ".tmp")
    with tarfile.open(tmp_archive, "w:gz") as tf:
        for path in sorted(sdk_dir.rglob("*")):
            rel = path.relative_to(sdk_dir).as_posix()
            if path.name.startswith("._") or path.name == ".DS_Store":
                continue
            info = tf.gettarinfo(str(path), arcname="./" + rel)
            info.uid = 0
            info.gid = 0
            info.uname = ""
            info.gname = ""
            if info.isdir():
                info.mode = 0o755
            elif path.parent in (sdk_dir / "bin", sdk_dir / "libexec"):
                info.mode = 0o755
            else:
                info.mode = 0o644
            if info.isfile():
                with path.open("rb") as fh:
                    tf.addfile(info, fh)
            else:
                tf.addfile(info)
    tmp_archive.replace(archive_path)


def _bundle_daemon(sdk: Path, daemon_path: Path, bundle_llvm: bool, triple: str):
    libexec = sdk / "libexec"
    libexec.mkdir(parents=True, exist_ok=True)
    dst_name = "zeno-daemon.exe" if "windows" in triple else "zeno-daemon"
    dst = libexec / dst_name
    shutil.copy2(daemon_path, dst)
    if not bundle_llvm or "windows" in triple:
        return
    libdir = sdk / "lib"
    libdir.mkdir(parents=True, exist_ok=True)
    if "darwin" in triple:
        otool = subprocess.check_output(["otool", "-L", str(dst)], text=True)
        for line in otool.splitlines()[1:]:
            dep = line.strip().split(" ", 1)[0]
            if "libLLVM" in Path(dep).name and Path(dep).is_file():
                target_lib = libdir / Path(dep).name
                shutil.copy2(dep, target_lib)
                subprocess.run(
                    ["install_name_tool", "-change", dep, f"@executable_path/../lib/{target_lib.name}", str(dst)],
                    check=True,
                )
    elif "linux" in triple:
        ldd = subprocess.check_output(["ldd", str(dst)], text=True)
        for line in ldd.splitlines():
            if "libLLVM" in line and "=>" in line:
                dep = line.split("=>", 1)[1].strip().split(" ", 1)[0]
                if Path(dep).is_file():
                    shutil.copy2(dep, libdir / Path(dep).name)
        if shutil.which("patchelf"):
            subprocess.run(["patchelf", "--set-rpath", "$ORIGIN/../lib", str(dst)], check=True)


def pack(args):
    triple = args.target or HOSTS.get((platform.system(), platform.machine()))
    if not triple:
        raise SystemExit(
            f"unsupported SDK host: {platform.system()} {platform.machine()} "
            "(supported: arm64 macOS, x86_64/aarch64 Linux, x86_64 Windows)"
        )
    is_windows = "windows" in triple
    dest = args.dest.resolve()
    if dest.exists():
        raise SystemExit(f"destination already exists: {dest}")
    dest.parent.mkdir(parents=True, exist_ok=True)
    env = dict(
        os.environ,
        ZENO_HOST_TRIPLE=triple,
        ZENO_STDLIB_FROM_SOURCE="0",
        ZENO_EXPORT_TEMPLATES="0",
        ZENO_DAEMON_NESTED="1",
    )
    llvm_major = _detect_clang_major(env)
    commit = _detect_git_commit()
    components = ["cli", "stdlib-compiled", "stdlib-src"]
    with tempfile.TemporaryDirectory(dir=dest.parent) as tmp:
        work = Path(tmp)
        sdk = work / "stage"
        (sdk / "bin").mkdir(parents=True)
        exe = sdk / ("bin/zeno.exe" if is_windows else "bin/zeno")
        shutil.copy2(args.compiler, exe)
        if args.daemon:
            _bundle_daemon(sdk, args.daemon.resolve(), args.bundle_llvm, triple)
            components.append("daemon")
            if args.bundle_llvm:
                components.append("llvm-libs")
        comp_toml = ", ".join(f'"{c}"' for c in components)
        (sdk / "toolchain.toml").write_text(
            f'layout = 2\n'
            f'version = "0.3.0"\n'
            f'commit = "{commit}"\n'
            f'host = "{triple}"\n'
            f'llvm_major = {llvm_major}\n'
            f'artifact_format = 3\n'
            f'components = [{comp_toml}]\n'
        )
        target = sdk / "targets" / triple
        runtime = target / "runtime"
        runtime.mkdir(parents=True)
        (target / "target.toml").write_text(f'triple = "{triple}"\nabi_version = 1\n')
        sources = sdk / "sources/stdlib"
        for name in PACKAGES:
            src = args.stdlib / name
            shutil.copytree(src / "src", sources / name / "src")
            for filename in ("Zeno.toml", "Zeno.api", "Zeno.lock"):
                if (src / filename).is_file():
                    shutil.copy2(src / filename, sources / name / filename)
        for kind, output in (("obj", work / "runtime.o"), ("bc", runtime / "libzeno-runtime.bc")):
            invoke(
                [exe, "build", sources / "runtime", "--release", "--emit", kind,
                 "--cache-dir", work / "runtime-cache", "-o", output],
                work,
                env,
            )
        invoke(["ar", "rcs", runtime / "libzeno-runtime.a", work / "runtime.o"], work, env)
        project = work / "warm.zn"
        project.write_text('use std.io\npub fun main() { io.println("warm") }\n')
        for mode in ("dev", "release"):
            warm = work / mode
            _, stats, _ = build(exe, project, warm, mode == "release", True, export=True, base_env=env)
            if stats["packages_compiled"] != 4 or stats["package_objects_compiled"] == 0:
                raise RuntimeError(f"{mode}: failed to produce standard packages: {stats}")
            for name in PACKAGES:
                store = (warm / "cache/query/package-artifacts" if name == "runtime"
                         else warm / "cache/build/deps") / name
                package = target / "packages" / (name + ".zpkg")
                _copy_clean_zpkg(store, package, with_objects=(name != "runtime"))
                shutil.copy2(store / "source.id", package / "source.id")
                shutil.copy2(sources / name / "Zeno.toml", package / "Zeno.toml")
        # Verify deduplication & cleanliness invariants for every published standard package.
        for name in PACKAGES:
            pkg_dir = target / "packages" / (name + ".zpkg")
            zpas = list(pkg_dir.rglob("*.zpa"))
            zpts = list(pkg_dir.rglob("*.zpt"))
            if len(zpas) != 1:
                raise RuntimeError(f"{name}.zpkg expected 1 shared .zpa blob, got {len(zpas)}")
            if len(zpts) > 1:
                raise RuntimeError(f"{name}.zpkg expected <=1 shared .zpt blob, got {len(zpts)}")
            if list(pkg_dir.rglob("*.irh")) or (pkg_dir / "artifact/tmp").exists():
                raise RuntimeError(f"{name}.zpkg contains uncleaned cache files")
        # The receipt input covers the exact published closure without scanning .zn files.
        digest = hashlib.sha256()
        for path in sorted(p for p in target.rglob("*") if p.is_file() and p != target / "target.toml"):
            digest.update(path.relative_to(target).as_posix().encode() + b"\x00")
            digest.update(hashlib.sha256(path.read_bytes()).digest())
        (target / "target.toml").write_text(
            f'triple = "{triple}"\n'
            f'abi_version = 1\n'
            f'variants = ["dev", "release"]\n'
            f'content = "{digest.hexdigest()}"\n'
        )
        assert not list(target.rglob("*.zti")) and not list(target.rglob("*.zn"))
        # Moving the directory invalidates all paths to the producer's source tree.
        relocated = work / "relocated"
        sdk.rename(relocated)
        detached = work / "detached-sources"
        (relocated / "sources").rename(detached)
        rel_exe = relocated / ("bin/zeno.exe" if is_windows else "bin/zeno")
        project.write_text(GENERIC)
        permissions = {}
        if not is_windows:
            permissions = {p: stat.S_IMODE(p.stat().st_mode) for p in [relocated, *relocated.rglob("*")]}
        try:
            for p, bits in permissions.items():
                p.chmod(bits & ~0o222)
            invoke([rel_exe, "check", project, "--cache-dir", work / "check"], work, env)
            for mode in ("dev", "release"):
                _, stats, binary = build(rel_exe, project, work / ("smoke-" + mode),
                                         mode == "release", False, base_env=env)
                if (stats["packages_reused"], stats["package_objects_compiled"]) != (4, 0):
                    raise RuntimeError(f"{mode}: installed package miss: {stats}")
                if subprocess.check_output([binary], cwd=work).replace(b"\r\n", b"\n") != b"sdk-ok\n":
                    raise RuntimeError("relocated generic application returned unexpected output")
        finally:
            for p, bits in permissions.items():
                p.chmod(bits)
        objects = relocated / "targets" / triple / "packages/alloc.zpkg/objects"
        objects.rename(work / "removed-objects")
        missing = subprocess.run([rel_exe, "build", project, "--cache-dir",
                                  work / "no-source-cache", "-o", work / "invalid"], cwd=work,
                                 env=env, capture_output=True)
        if not missing.returncode or b"alloc" not in missing.stderr:
            raise RuntimeError(f"missing alloc code without sources: {missing.stderr!r}")
        detached.rename(relocated / "sources")
        _, stats, binary = build(rel_exe, project, work / "fallback", False, False, base_env=env)
        if (stats["packages_compiled"], stats["packages_reused"]) != (1, 3):
            raise RuntimeError(f"expected only alloc to rebuild: {stats}")
        if subprocess.check_output([binary], cwd=work).replace(b"\r\n", b"\n") != b"sdk-ok\n" or objects.exists():
            raise RuntimeError("source fallback failed or modified installed package")
        (work / "removed-objects").rename(objects)
        if not is_windows:
            for path in relocated.rglob("*"):
                is_exec = path.is_dir() or path.parent in (relocated / "bin", relocated / "libexec")
                path.chmod(0o755 if is_exec else 0o644)
        relocated.rename(dest)
        if args.archive:
            _create_clean_tarball(dest, args.archive)
        print(dest)


def bench(args):
    if args.runs < 1:
        raise SystemExit("--runs must be positive")
    exe = args.sdk.resolve() / ("bin/zeno.exe" if platform.system() == "Windows" else "bin/zeno")
    project = args.project.resolve()
    rows = []
    with tempfile.TemporaryDirectory() as tmp:
        for i in range(args.runs):
            for source in ((True, False) if i % 2 == 0 else (False, True)):
                mode = "source" if source else "installed"
                elapsed, stats, _ = build(exe, project, Path(tmp) / f"{i}-{mode}",
                                          args.release, source)
                if ((source and (stats["packages_compiled"] < 4 or stats["packages_reused"] != 0))
                        or (not source and stats["packages_reused"] < 4)):
                    raise RuntimeError(f"{mode}: benchmark requires a hosted project and four matched standard packages")
                rows.append(dict(mode=mode, wall_ns=elapsed, **{k: stats[k] for k in
                            ("packages_compiled", "packages_reused", "package_objects_compiled",
                             "package_objects_reused", "objects_compiled", "instances_created")}))
    medians = {m: statistics.median(r["wall_ns"] for r in rows if r["mode"] == m)
               for m in ("source", "installed")}
    print(json.dumps(dict(project=str(project), release=args.release,
                          compiler_sha256=hashlib.sha256(exe.read_bytes()).hexdigest(),
                          median_ns=medians, samples=rows), indent=2))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    p = sub.add_parser("pack", help="build and validate a host SDK (layout = 2) before publication")
    p.add_argument("--compiler", type=Path, required=True)
    p.add_argument("--stdlib", type=Path, default=Path(__file__).resolve().parents[1] / "lib/zeno")
    p.add_argument("--dest", type=Path, required=True)
    p.add_argument("--target", choices=sorted(set(HOSTS.values())), default=None)
    p.add_argument("--daemon", type=Path, default=None, help="optional zeno-daemon binary for Full SDK")
    p.add_argument("--bundle-llvm", action="store_true", help="bundle libLLVM next to daemon with relative rpath")
    p.add_argument("--archive", type=Path, default=None, help="also emit a clean deterministic .tar.gz archive")
    p = sub.add_parser("bench", help="compare source and installed standard packages")
    p.add_argument("--sdk", type=Path, required=True)
    p.add_argument("--project", type=Path, required=True)
    p.add_argument("--release", action="store_true")
    p.add_argument("--runs", type=int, default=5)
    p = sub.add_parser("package", help="publish a library .zpkg closure via native `zeno package`")
    p.add_argument("--compiler", type=Path, required=True)
    p.add_argument("--project", type=Path, required=True)
    p.add_argument("--dest", type=Path, required=True)
    args = parser.parse_args()
    if args.command == "package":
        subprocess.run(
            [str(args.compiler.resolve()), "package", "--project", str(args.project), "--dest", str(args.dest)],
            check=True,
        )
    else:
        (pack if args.command == "pack" else bench)(args)


if __name__ == "__main__":
    main()
