"""Integration test for publishing and consuming third-party compiled packages."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

from toolchain_sdk import HOSTS, build


def write(root, name, kind, deps, source, version="1.0.0"):
    (root / "src").mkdir(parents=True)
    ver_line = f'version = "{version}"\n' if version is not None else ""
    (root / "Zeno.toml").write_text(
        f'[package]\nname = "{name}"\n{ver_line}kind = "{kind}"\n'
        f'[dependencies]\nstd = "builtin"\n{deps}\n'
    )
    (root / "src/lib.zn").write_text(source)


def expected_triple(env):
    explicit = env.get("ZENO_HOST_TRIPLE", "")
    if explicit:
        return explicit
    import platform
    return HOSTS[(platform.system(), platform.machine())]


def assert_clean_zpkg(pkg_dir: Path, expected_variants: int):
    assert len(list((pkg_dir / "artifact/blk").rglob("*.zpa"))) == 1, pkg_dir
    assert len(list((pkg_dir / "artifact/var").glob("*.zpv"))) == expected_variants, pkg_dir
    assert not list(pkg_dir.rglob("*.irh")), pkg_dir
    assert not (pkg_dir / "artifact/tmp").exists(), pkg_dir
    assert not list(pkg_dir.rglob("*.zti")), pkg_dir
    assert not list(pkg_dir.rglob("*.zn")), pkg_dir
    assert list((pkg_dir / "objects").glob("*.zobj")), pkg_dir
    assert (pkg_dir / "package.id").is_file(), pkg_dir


def verify(exe):
    env = dict(os.environ, ZENO_DAEMON_NESTED="1")
    triple = expected_triple(env)
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
        root = Path(tmp)
        src = root / "producer"
        write(src / "leaf", "leaf", "library", "", "pub fun number() -> I32 { return 41 }\n")
        write(
            src / "kit",
            "kit",
            "library",
            'leaf = { path = "../leaf" }',
            "use leaf.lib.number\nfun helper() -> I32 { return number() +% 1 }\n"
            "pub fun pair<T>(x: T) -> (T, I32) { return (move x, helper()) }\n",
        )
        with (src / "kit/Zeno.toml").open("a") as manifest:
            manifest.write(
                '[tests.dependencies]\nfixture = { path = "../testOnly" }\n'
                '[benchmark.dependencies]\ninputs = { path = "../benchmarkOnly" }\n'
            )
        (src / "kit/src/project.zn").write_text(
            'use std.io\nfun first() -> I32 { io.println("first")\nreturn 1 }\n'
            'fun second() -> I32 { io.println("second")\nreturn 2 }\n'
            'fun third() -> I32 { io.println("third")\nreturn 3 }\n'
            "pub fun choose<T>(x: T, outer: Bool, inner: Bool) -> (T, I32) {\n"
            "return if outer { if inner { (move x, first()) } else { (move x, second()) } }"
            " else { (move x, third()) }\n}\n"
            "const base: (I32, I32) = (3, 8)\n"
            "pub fun counted<T>(x: T, n: I32) -> (T, I32) {\n"
            "var i: I32 = 0\nwhile i < n { i +%= 1 }\n"
            "let step = i\nlet apply = |v: I32| { step +% v }\n"
            "return (move x, apply(base.0))\n}\n"
        )

        # 1. Removed legacy flags MUST be rejected with usage error (exit code 2).
        for bad_args in (
            [exe, "package", "--project", src / "kit", "-o", root / "legacy1.zpkg"],
            [exe, "package", src / "kit", "--dest", root / "legacy2.zpkg"],
            [exe, "build", src / "kit", "--dev"],
        ):
            bad_cli = subprocess.run(bad_args, env=env, capture_output=True)
            assert bad_cli.returncode == 2, (bad_args, bad_cli.returncode, bad_cli.stderr)

        # 2. --dry-run from package root (zero positional path!) plans stratified debug & release without writing.
        kit_dir = src / "kit"
        dry = json.loads(
            subprocess.check_output([exe, "package", "--dry-run", "--json"], cwd=kit_dir, env=env)
        )
        assert dry["status"] == "dry_run" and dry["dry_run"] is True, dry
        assert dry["package"] == "kit" and dry["version"] == "1.0.0" and dry["target"] == triple, dry
        assert [o["profile"] for o in dry["outputs"]] == ["debug", "release"], dry
        assert not (kit_dir / "build/out").exists(), "dry-run must not create build/out"

        # 3. Zero-arg `zeno package` from package root emits stratified debug & release under build/out/<triple>/<profile>/!
        strat = json.loads(subprocess.check_output([exe, "package", "--json"], cwd=kit_dir, env=env))
        assert strat["status"] == "ok" and strat["target"] == triple, strat
        assert len(strat["outputs"]) == 2, strat
        debug_pkg = kit_dir / "build/out" / triple / "debug/kit-1.0.0.zpkg"
        release_pkg = kit_dir / "build/out" / triple / "release/kit-1.0.0.zpkg"
        assert Path(strat["outputs"][0]["path"]).resolve() == debug_pkg.resolve(), strat
        assert Path(strat["outputs"][1]["path"]).resolve() == release_pkg.resolve(), strat
        assert all(o["verified"] and o["reused_packages"] >= 2 for o in strat["outputs"]), strat
        for stratified_pkg in (debug_pkg, release_pkg):
            assert_clean_zpkg(stratified_pkg, expected_variants=1)
            assert_clean_zpkg(stratified_pkg / "deps/leaf.zpkg", expected_variants=1)
            manifest_txt = (stratified_pkg / "Zeno.toml").read_text()
            assert "testOnly" not in manifest_txt and "benchmarkOnly" not in manifest_txt

        # 4. Existing destination refused without --force; allowed with --force (and --no-verify works).
        refused = subprocess.run([exe, "package"], cwd=kit_dir, env=env, capture_output=True)
        assert refused.returncode == 1 and b"--force" in refused.stderr, refused.stderr
        forced = json.loads(
            subprocess.check_output(
                [exe, "package", "--release", "--force", "--no-verify", "--json"],
                cwd=kit_dir,
                env=env,
            )
        )
        assert len(forced["outputs"]) == 1 and forced["outputs"][0]["overwrote"] is True, forced
        assert forced["outputs"][0]["verified"] is False, forced

        # 5. Library WITHOUT `version` in Zeno.toml defaults cleanly to 0.0.0 (zero-arg + --release / -o <dir>).
        nover = root / "noVerLib"
        write(nover, "noVerLib", "library", "", "pub fun seven() -> I32 { return 7 }\n", version=None)
        nv_rel = json.loads(
            subprocess.check_output([exe, "package", "--release", "--json"], cwd=nover, env=env)
        )
        assert nv_rel["version"] == "0.0.0", nv_rel
        nv_rel_path = nover / "build/out" / triple / "release/noVerLib-0.0.0.zpkg"
        assert Path(nv_rel["outputs"][0]["path"]).resolve() == nv_rel_path.resolve(), nv_rel
        assert 'version = "0.0.0"' in (nv_rel_path / "Zeno.toml").read_text()
        assert_clean_zpkg(nv_rel_path, expected_variants=1)

        custom_out_dir = root / "dist"
        nv_dbg = json.loads(
            subprocess.check_output(
                [exe, "package", nover, "--debug", "--target", triple, "-o", custom_out_dir, "--json"],
                env=env,
            )
        )
        nv_dbg_path = custom_out_dir / triple / "debug/noVerLib-0.0.0.zpkg"
        assert Path(nv_dbg["outputs"][0]["path"]).resolve() == nv_dbg_path.resolve(), nv_dbg
        assert_clean_zpkg(nv_dbg_path, expected_variants=1)

        # 6. Explicit `-o <dest.zpkg>` builds a single combined multi-variant bundle (debug + release).
        published = root / "staged" / "kit.zpkg"
        combined = json.loads(
            subprocess.check_output([exe, "package", kit_dir, "-o", published, "--json"], env=env)
        )
        assert len(combined["outputs"]) == 1 and combined["outputs"][0]["profile"] == "debug+release", combined
        assert_clean_zpkg(published, expected_variants=2)
        assert_clean_zpkg(published / "deps/leaf.zpkg", expected_variants=2)

        # Relocate stratified debug & release packages and combined bundle, then delete ALL producer sources!
        is_sdk = (exe.resolve().parent.parent / "toolchain.toml").is_file()
        app = root / "user"
        write(
            app,
            "consumer",
            "application",
            'kit = { path = "vendor/kit.zpkg" }',
            "use kit.lib.pair\nuse kit.project.{choose, counted}\nuse std.io\nstruct Fruit { n: I32 }\n"
            "pub fun main() {\nlet p = pair::<Fruit>(Fruit { n: 7 })\n"
            "let a = choose::<Fruit>(Fruit { n: 8 }, true, true)\n"
            "let b = choose::<Fruit>(Fruit { n: 9 }, true, false)\n"
            "let c = choose::<Fruit>(Fruit { n: 10 }, false, true)\n"
            "let d = counted::<Fruit>(Fruit { n: 11 }, 4)\n"
            "if d.0.n == 11 && d.1 == 7 && p.0.n == 7 && p.1 == 42 && a.0.n == 8 && a.1 == 1 && "
            'b.0.n == 9 && b.1 == 2 && c.0.n == 10 && c.1 == 3 { io.println("ok") } }\n',
        )
        (app / "src/lib.zn").rename(app / "src/main.zn")
        vendor = app / "vendor"
        vendor.mkdir()
        reloc_debug = vendor / "kit-debug.zpkg"
        reloc_release = vendor / "kit-release.zpkg"
        package = vendor / "kit.zpkg"
        debug_pkg.rename(reloc_debug)
        release_pkg.rename(reloc_release)
        manifest = app / "Zeno.toml"
        installed_manifest = manifest.read_text()
        manifest.write_text(installed_manifest.replace("vendor/kit.zpkg", "../producer/kit"))
        expected = b"first\nsecond\nthird\nok\n"
        _, _, reference = build(exe, app, root / "source-reference", False, True)
        assert subprocess.check_output([reference], cwd=root).replace(b"\r\n", b"\n") == expected
        shutil.rmtree(src)
        published.rename(package)

        # 7. Consume stratified single-profile .zpkg packages in their matching profile.
        for release, vpath in ((False, "vendor/kit-debug.zpkg"), (True, "vendor/kit-release.zpkg")):
            manifest.write_text(installed_manifest.replace("vendor/kit.zpkg", vpath))
            _, stats, binary = build(
                exe, app, root / ("strat-release" if release else "strat-debug"), release, False
            )
            assert stats["packages_reused"] >= 2, stats
            if is_sdk:
                assert (
                    stats["packages_reused"],
                    stats["packages_compiled"],
                    stats["package_objects_compiled"],
                ) == (6, 0, 0), stats
            assert subprocess.check_output([binary], cwd=root).replace(b"\r\n", b"\n") == expected

        # 8. Consume combined vendor/kit.zpkg across search, check, debug, release, and missing-object failure.
        manifest.write_text(installed_manifest)
        search_cache = root / "discovery-cache"
        query = json.loads(
            subprocess.check_output(
                [exe, "search", app, "kit.lib", "--deps", "--cache-dir", search_cache],
                cwd=root,
                env=env,
            )
        )
        assert query["coverage"]["status"] == "complete", query["coverage"]
        assert any(
            row["importPath"] == "kit.lib.pair" and "pair<" in row["signature"]
            for row in query["items"]
        ), query["items"]
        assert not any(row["symbol"] == "kit.lib.helper" for row in query["items"])
        assert not any(p.is_file() for p in search_cache.rglob("*"))
        subprocess.run([exe, "check", app, "--cache-dir", root / "check"], cwd=root, env=env, check=True)
        for release in (False, True):
            _, stats, binary = build(
                exe, app, root / ("release" if release else "debug"), release, False
            )
            assert stats["packages_reused"] >= 2, stats
            if is_sdk:
                assert (
                    stats["packages_reused"],
                    stats["packages_compiled"],
                    stats["package_objects_compiled"],
                ) == (6, 0, 0), stats
            assert subprocess.check_output([binary], cwd=root).replace(b"\r\n", b"\n") == expected
        objects = list((package / "objects").rglob("*.zobj"))
        assert objects
        for obj in objects:
            obj.unlink()
        bad = subprocess.run(
            [exe, "build", app, "--cache-dir", root / "bad-cache", "-o", root / "bad"],
            cwd=root,
            env=env,
            capture_output=True,
        )
        assert bad.returncode and b"kit" in bad.stderr and not (root / "bad").exists(), bad.stderr
        assert not list(vendor.rglob("build"))
        print(
            "PASS: canonical zeno package (zero-arg stratified target/profile, optional version, "
            "--dry-run, --force, --no-verify, combined -o .zpkg, relocated source-free consumers)"
        )


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path, required=True)
    verify(parser.parse_args().compiler.resolve())
