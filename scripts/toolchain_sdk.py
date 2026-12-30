"""Build a relocatable host SDK (layout = 3) via `zeno toolchain pack` and emit deterministic archives."""
import argparse
import hashlib
import json
import os
import platform
import shutil
import statistics
import subprocess
import sys
import tarfile
import tempfile
import time
import zipfile
from pathlib import Path


PACKAGES = ("core", "runtime", "alloc", "std")
HOSTS = {
    ("Darwin", "arm64"): "aarch64-apple-darwin",
    ("Linux", "x86_64"): "x86_64-unknown-linux-gnu",
    ("Linux", "aarch64"): "aarch64-unknown-linux-gnu",
    ("Windows", "AMD64"): "x86_64-pc-windows-gnu",
}


def invoke(argv, work, env):
    subprocess.run([str(x) for x in argv], cwd=work, env=env, check=True, stdout=sys.stderr)


def build(exe, project, work, release, source, export=False, base_env=None, debug_info=False):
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
    argv = [
        exe,
        "build",
        project,
        "--release" if release else "--debug",
        "--cache-dir",
        cache,
        "-o",
        binary,
    ]
    if debug_info:
        argv.append("-g")
    start = time.perf_counter_ns()
    invoke(argv, work, env)
    elapsed = time.perf_counter_ns() - start
    return elapsed, json.loads(stats.read_text()), binary


def _iter_clean_tree(root_dir: Path):
    for path in sorted(root_dir.rglob("*")):
        if path.name.startswith("._") or path.name == ".DS_Store":
            continue
        yield path


def _write_clean_tar_entries(tf: tarfile.TarFile, root_dir: Path):
    for path in _iter_clean_tree(root_dir):
        rel = path.relative_to(root_dir).as_posix()
        arcname = "./" + rel
        if path.is_symlink():
            info = tarfile.TarInfo(name=arcname)
            info.type = tarfile.SYMTYPE
            info.linkname = os.readlink(path)
            info.uid = 0
            info.gid = 0
            info.uname = ""
            info.gname = ""
            info.mtime = 0
            info.mode = 0o777
            tf.addfile(info)
            continue
        info = tf.gettarinfo(str(path), arcname=arcname)
        info.uid = 0
        info.gid = 0
        info.uname = ""
        info.gname = ""
        info.mtime = 0
        if info.isdir():
            info.mode = 0o755
        elif path.parent in (root_dir / "bin", root_dir / "libexec"):
            info.mode = 0o755
        else:
            info.mode = 0o644
        if info.isfile():
            with path.open("rb") as fh:
                tf.addfile(info, fh)
        else:
            tf.addfile(info)


def create_clean_tarball(src_dir: Path, archive_path: Path):
    archive_path = archive_path.resolve()
    archive_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_archive = archive_path.with_name(archive_path.name + ".tmp")
    with tarfile.open(tmp_archive, "w:gz") as tf:
        _write_clean_tar_entries(tf, src_dir)
    tmp_archive.replace(archive_path)


def create_clean_tar_zst(src_dir: Path, archive_path: Path):
    archive_path = archive_path.resolve()
    archive_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_tar = archive_path.with_name(archive_path.name + ".tar.tmp")
    tmp_zst = archive_path.with_name(archive_path.name + ".tmp")
    try:
        with tarfile.open(tmp_tar, "w") as tf:
            _write_clean_tar_entries(tf, src_dir)
        zstd_bin = shutil.which("zstd")
        if zstd_bin:
            subprocess.run(
                [zstd_bin, "-T0", "-19", "-f", "-q", str(tmp_tar), "-o", str(tmp_zst)],
                check=True,
            )
        else:
            try:
                from compression import zstd as py_zstd  # Python 3.14+
            except ImportError as exc:
                raise SystemExit(
                    "zstd CLI not found and Python compression.zstd unavailable for --archive-zst"
                ) from exc
            tmp_zst.write_bytes(py_zstd.compress(tmp_tar.read_bytes(), level=19))
        tmp_zst.replace(archive_path)
    finally:
        for p in (tmp_tar, tmp_zst):
            if p.exists():
                p.unlink()


def create_clean_zip(src_dir: Path, zip_path: Path):
    zip_path = zip_path.resolve()
    zip_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_zip = zip_path.with_name(zip_path.name + ".tmp")
    try:
        with zipfile.ZipFile(tmp_zip, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
            for path in _iter_clean_tree(src_dir):
                if path.is_dir() or path.is_symlink():
                    continue
                rel = path.relative_to(src_dir).as_posix()
                zi = zipfile.ZipInfo(filename=rel, date_time=(2026, 1, 1, 0, 0, 0))
                zi.compress_type = zipfile.ZIP_DEFLATED
                is_exec = path.parent in (src_dir / "bin", src_dir / "libexec")
                zi.external_attr = ((0o100755 if is_exec else 0o100644) << 16)
                zf.writestr(zi, path.read_bytes())
        tmp_zip.replace(zip_path)
    finally:
        if tmp_zip.exists():
            tmp_zip.unlink()


def pack(args):
    triple = args.target or HOSTS.get((platform.system(), platform.machine()))
    if not triple:
        raise SystemExit(
            f"unsupported SDK host: {platform.system()} {platform.machine()} "
            "(supported: arm64 macOS, x86_64/aarch64 Linux, x86_64 Windows)"
        )
    dest = args.dest.resolve()
    compiler = args.compiler.resolve()
    stdlib = args.stdlib.resolve()
    argv = [
        str(compiler),
        "toolchain",
        "pack",
        "--compiler",
        str(compiler),
        "--stdlib",
        str(stdlib),
        "--target",
        triple,
        "-o",
        str(dest),
    ]
    if args.llvm_worker:
        argv += ["--llvm-worker", str(args.llvm_worker.resolve())]
    if args.bundle_llvm:
        argv.append("--bundle-llvm")
    if args.bundle_lld:
        argv.append("--bundle-lld")
    if args.lld:
        argv += ["--lld", str(args.lld.resolve())]
    if args.split_target:
        argv += ["--split-target", str(args.split_target.resolve())]
    if args.sysroot:
        argv += ["--sysroot", str(args.sysroot.resolve())]
    if args.sign_key:
        argv += ["--sign-key", str(args.sign_key.resolve())]
    if args.no_freestanding:
        argv.append("--no-freestanding")
    if args.no_debug_info:
        argv.append("--no-debug-info")
    if args.no_verify:
        argv.append("--no-verify")
    if args.force:
        argv.append("--force")
    if args.jobs:
        argv += ["--jobs", str(args.jobs)]

    env = dict(os.environ, ZENO_DAEMON_NESTED="1")
    subprocess.run(argv, env=env, check=True)

    if args.archive:
        create_clean_tarball(dest, args.archive)
    if args.archive_zst:
        create_clean_tar_zst(dest, args.archive_zst)
    if args.archive_zip:
        create_clean_zip(dest, args.archive_zip)
    if args.split_target and args.split_target_archive:
        create_clean_tarball(args.split_target.resolve(), args.split_target_archive)
    if args.split_target and args.split_target_zst:
        create_clean_tar_zst(args.split_target.resolve(), args.split_target_zst)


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
                elapsed, stats, _ = build(
                    exe, project, Path(tmp) / f"{i}-{mode}", args.release, source
                )
                if (source and (stats["packages_compiled"] < 4 or stats["packages_reused"] != 0)) or (
                    not source and stats["packages_reused"] < 4
                ):
                    raise RuntimeError(
                        f"{mode}: benchmark requires a hosted project and four matched standard packages"
                    )
                rows.append(
                    dict(
                        mode=mode,
                        wall_ns=elapsed,
                        **{
                            k: stats[k]
                            for k in (
                                "packages_compiled",
                                "packages_reused",
                                "package_objects_compiled",
                                "package_objects_reused",
                                "objects_compiled",
                                "instances_created",
                            )
                        },
                    )
                )
    medians = {
        m: statistics.median(r["wall_ns"] for r in rows if r["mode"] == m)
        for m in ("source", "installed")
    }
    print(
        json.dumps(
            dict(
                project=str(project),
                release=args.release,
                compiler_sha256=hashlib.sha256(exe.read_bytes()).hexdigest(),
                median_ns=medians,
                samples=rows,
            ),
            indent=2,
        )
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    p = sub.add_parser("pack", help="build and validate a host SDK (layout = 3) via zeno toolchain pack")
    p.add_argument("--compiler", type=Path, required=True)
    p.add_argument("--stdlib", type=Path, default=Path(__file__).resolve().parents[1] / "lib/zeno")
    p.add_argument("--dest", type=Path, required=True)
    p.add_argument("--target", choices=sorted(set(HOSTS.values())), default=None)
    p.add_argument("--llvm-worker", type=Path, default=None, help="optional zeno-llvm-worker binary for Full SDK")
    p.add_argument("--bundle-llvm", action="store_true", help="bundle libLLVM next to llvm-worker/lld with relative rpath")
    p.add_argument("--bundle-lld", action="store_true", help="bundle host lld driver into libexec/ with relative rpath")
    p.add_argument("--lld", type=Path, default=None, help="explicit lld binary path when bundling lld")
    p.add_argument("--split-target", type=Path, default=None, help="also emit a standalone installable target sysroot dir")
    p.add_argument("--sysroot", type=Path, default=None, help="optional cross-target C/CRT sysroot directory to bundle into targets/<triple>/sysroot/")
    p.add_argument("--sign-key", type=Path, default=None, help="optional Ed25519 signing key file to sign CHECKSUMS.sha256 -> CHECKSUMS.sig")
    p.add_argument("--no-freestanding", action="store_true", help="skip precompiling freestanding core/alloc variants")
    p.add_argument("--no-debug-info", action="store_true", help="skip precompiling hosted debug -g variant")
    p.add_argument("--no-verify", action="store_true", help="skip relocated self-verification")
    p.add_argument("--force", action="store_true", help="overwrite existing destination directory")
    p.add_argument("--jobs", type=int, default=0, help="worker parallelism for packing")
    p.add_argument("--archive", type=Path, default=None, help="also emit a clean deterministic .tar.gz archive")
    p.add_argument("--archive-zst", type=Path, default=None, help="also emit a clean deterministic .tar.zst archive")
    p.add_argument("--archive-zip", type=Path, default=None, help="also emit a clean deterministic .zip archive")
    p.add_argument("--split-target-archive", type=Path, default=None, help="emit .tar.gz archive for --split-target")
    p.add_argument("--split-target-zst", type=Path, default=None, help="emit .tar.zst archive for --split-target")

    b = sub.add_parser("bench", help="compare source and installed standard packages")
    b.add_argument("--sdk", type=Path, required=True)
    b.add_argument("--project", type=Path, required=True)
    b.add_argument("--release", action="store_true")
    b.add_argument("--runs", type=int, default=5)
    args = parser.parse_args()
    (pack if args.command == "pack" else bench)(args)


if __name__ == "__main__":
    main()
