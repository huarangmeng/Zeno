"""Build a relocatable host SDK and measure cold builds (Python standard library)."""
import argparse
import hashlib
import json
import os
import platform
import shutil
import statistics
import stat
import subprocess
import sys
import tempfile
import time
from pathlib import Path


PACKAGES = ("core", "runtime", "alloc", "std")
HOSTS = {("Darwin", "arm64"): "aarch64-apple-darwin",
         ("Linux", "x86_64"): "x86_64-unknown-linux-gnu"}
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
    env = dict(os.environ if base_env is None else base_env, ZENO_STDLIB_FROM_SOURCE="1" if source else "0",
               ZENO_EXPORT_TEMPLATES="1" if export else "0")
    stats = work / "stats.json"
    binary = work / "program"
    env["ZENO_STATS_JSON"] = str(stats)
    start = time.perf_counter_ns()
    invoke([exe, "build", project, *(["--release"] if release else []),
            "--cache-dir", cache, "-o", binary], work, env)
    elapsed = time.perf_counter_ns() - start
    return elapsed, json.loads(stats.read_text()), binary


def pack(args):
    triple = HOSTS.get((platform.system(), platform.machine()))
    if not triple:
        raise SystemExit("host SDK packaging currently requires arm64 macOS or x86_64 Linux")
    dest = args.dest.resolve()
    if dest.exists():
        raise SystemExit(f"destination already exists: {dest}")
    dest.parent.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, ZENO_HOST_TRIPLE=triple, ZENO_STDLIB_FROM_SOURCE="0", ZENO_EXPORT_TEMPLATES="0")
    with tempfile.TemporaryDirectory(dir=dest.parent) as tmp:
        work = Path(tmp)
        sdk = work / "stage"
        (sdk / "bin").mkdir(parents=True)
        exe = sdk / "bin/zeno"
        shutil.copy2(args.compiler, exe)
        helpers = sdk / "libexec"
        helpers.mkdir()
        for script in ("compiled_package.py", "toolchain_sdk.py"):
            shutil.copy2(Path(__file__).with_name(script), helpers / script)
        launcher = sdk / "bin/zeno-package"
        launcher.write_text("#!/usr/bin/env python3\nimport sys\nfrom pathlib import Path\n"
                            "sys.dont_write_bytecode = True\n"
                            "sdk = Path(__file__).resolve().parents[1]\n"
                            "sys.path.insert(0, str(sdk / 'libexec'))\n"
                            "from toolchain_sdk import main\n"
                            "sys.argv[1:1] = ['package', '--compiler', str(sdk / 'bin/zeno')]\n"
                            "main()\n")
        (sdk / "toolchain.toml").write_text("layout = 1\n")
        target = sdk / "targets" / triple
        runtime = target / "runtime"
        runtime.mkdir(parents=True)
        (target / "target.toml").write_text(f'triple = "{triple}"\n')
        sources = sdk / "sources/stdlib"
        for name in PACKAGES:
            src = args.stdlib / name
            shutil.copytree(src / "src", sources / name / "src")
            for filename in ("Zeno.toml", "Zeno.api", "Zeno.lock"):
                if (src / filename).is_file():
                    shutil.copy2(src / filename, sources / name / filename)
        for kind, output in (("obj", work / "runtime.o"), ("bc", runtime / "libzeno-runtime.bc")):
            invoke([exe, "build", sources / "runtime", "--release", "--emit", kind,
                    "--cache-dir", work / "runtime-cache", "-o", output], work, env)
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
                for section in (("artifact",) if name == "runtime" else ("artifact", "objects")):
                    shutil.copytree(store / section, package / section, dirs_exist_ok=True)
                shutil.copy2(store / "source.id", package / "source.id")
                shutil.copy2(sources / name / "Zeno.toml", package / "Zeno.toml")
        # The receipt input covers the exact published closure without scanning .zn files.
        digest = hashlib.sha256()
        for path in sorted(p for p in target.rglob("*") if p.is_file() and p != target / "target.toml"):
            digest.update(path.relative_to(target).as_posix().encode() + b"\x00")
            digest.update(hashlib.sha256(path.read_bytes()).digest())
        (target / "target.toml").write_text(
            f'triple = "{triple}"\ncontent = "{digest.hexdigest()}"\n')
        assert not list(target.rglob("*.zti")) and not list(target.rglob("*.zn"))
        # Moving the directory invalidates all paths to the producer's source tree.
        relocated = work / "relocated"
        sdk.rename(relocated)
        detached = work / "detached-sources"
        (relocated / "sources").rename(detached)
        project.write_text(GENERIC)
        permissions = {p: stat.S_IMODE(p.stat().st_mode) for p in [relocated, *relocated.rglob("*")]}
        try:
            for p, bits in permissions.items():
                p.chmod(bits & ~0o222)
            invoke([relocated / "bin/zeno", "check", project, "--cache-dir", work / "check"], work, env)
            for mode in ("dev", "release"):
                _, stats, binary = build(relocated / "bin/zeno", project, work / ("smoke-" + mode),
                                         mode == "release", False, base_env=env)
                if (stats["packages_reused"], stats["package_objects_compiled"]) != (4, 0):
                    raise RuntimeError(f"{mode}: installed package miss: {stats}")
                if subprocess.check_output([binary], cwd=work) != b"sdk-ok\n":
                    raise RuntimeError("relocated generic application returned unexpected output")
        finally:
            for p, bits in permissions.items():
                p.chmod(bits)
        objects = relocated / "targets" / triple / "packages/alloc.zpkg/objects"
        objects.rename(work / "removed-objects")
        missing = subprocess.run([relocated / "bin/zeno", "build", project, "--cache-dir",
                                  work / "no-source-cache", "-o", work / "invalid"], cwd=work,
                                 env=env, capture_output=True)
        if not missing.returncode or b"alloc" not in missing.stderr:
            raise RuntimeError(f"missing alloc code without sources: {missing.stderr!r}")
        detached.rename(relocated / "sources")
        _, stats, binary = build(relocated / "bin/zeno", project, work / "fallback", False, False, base_env=env)
        if (stats["packages_compiled"], stats["packages_reused"]) != (1, 3):
            raise RuntimeError(f"expected only alloc to rebuild: {stats}")
        if subprocess.check_output([binary], cwd=work) != b"sdk-ok\n" or objects.exists():
            raise RuntimeError("source fallback failed or modified installed package")
        (work / "removed-objects").rename(objects)
        # Cache blobs are private to their producing user; an installed SDK is shared.
        for path in relocated.rglob("*"):
            path.chmod(0o755 if path.is_dir() or path.parent == relocated / "bin" else 0o644)
        relocated.rename(dest)
        print(dest)


def bench(args):
    if args.runs < 1:
        raise SystemExit("--runs must be positive")
    exe = args.sdk.resolve() / "bin/zeno"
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
    p = sub.add_parser("pack", help="build and validate a host SDK before publication")
    p.add_argument("--compiler", type=Path, required=True)
    p.add_argument("--stdlib", type=Path, default=Path(__file__).resolve().parents[1] / "lib/zeno")
    p.add_argument("--dest", type=Path, required=True)
    p = sub.add_parser("bench", help="compare source and installed standard packages")
    p.add_argument("--sdk", type=Path, required=True)
    p.add_argument("--project", type=Path, required=True)
    p.add_argument("--release", action="store_true")
    p.add_argument("--runs", type=int, default=5)
    p = sub.add_parser("package", help="publish a library and its offline dependencies (Python 3.11+)")
    p.add_argument("--compiler", type=Path, required=True)
    p.add_argument("--project", type=Path, required=True)
    p.add_argument("--dest", type=Path, required=True)
    args = parser.parse_args()
    if args.command == "package":
        from compiled_package import publish
        publish(args, build)
    else:
        (pack if args.command == "pack" else bench)(args)


if __name__ == "__main__":
    main()
