"""Integration test for publishing and consuming third-party compiled packages."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from toolchain_sdk import build


def write(root, name, kind, deps, source):
    (root / "src").mkdir(parents=True)
    (root / "Zeno.toml").write_text(f'[package]\nname = "{name}"\nversion = "1.0.0"\nkind = "{kind}"\n[dependencies]\nstd = "builtin"\n{deps}\n')
    (root / "src/lib.zn").write_text(source)


def verify(exe):
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        src = root / "producer"
        write(src / "leaf", "leaf", "library", "", "pub fun number() -> I32 { return 41 }\n")
        write(src / "kit", "kit", "library", 'leaf = { path = "../leaf" }',
              "use leaf.lib.number\nfun helper() -> I32 { return number() +% 1 }\n"
              "pub fun pair<T>(x: T) -> (T, I32) { return (move x, helper()) }\n")
        with (src / "kit/Zeno.toml").open("a") as manifest:
            manifest.write('[tests.dependencies]\nfixture = { path = "../testOnly" }\n'
                           '[benchmark.dependencies]\ninputs = { path = "../benchmarkOnly" }\n')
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
            "return (move x, apply(base.0))\n}\n")
        published = root / "build" / "kit.zpkg"
        launcher = exe.with_name("zeno-package")
        command = ([launcher] if launcher.is_file() else
                   [sys.executable, Path(__file__).with_name("toolchain_sdk.py"), "package", "--compiler", exe])
        subprocess.run([*command, "--project", src / "kit", "--dest", published], check=True)
        published_manifest = (published / "Zeno.toml").read_text()
        assert "testOnly" not in published_manifest and "benchmarkOnly" not in published_manifest
        app = root / "user"
        write(app, "consumer", "application", 'kit = { path = "vendor/kit.zpkg" }',
              "use kit.lib.pair\nuse kit.project.{choose, counted}\nuse std.io\nstruct Fruit { n: I32 }\n"
              "pub fun main() {\nlet p = pair::<Fruit>(Fruit { n: 7 })\n"
              "let a = choose::<Fruit>(Fruit { n: 8 }, true, true)\n"
              "let b = choose::<Fruit>(Fruit { n: 9 }, true, false)\n"
              "let c = choose::<Fruit>(Fruit { n: 10 }, false, true)\n"
              "let d = counted::<Fruit>(Fruit { n: 11 }, 4)\n"
              "if d.0.n == 11 && d.1 == 7 && p.0.n == 7 && p.1 == 42 && a.0.n == 8 && a.1 == 1 && "
              'b.0.n == 9 && b.1 == 2 && c.0.n == 10 && c.1 == 3 { io.println("ok") } }\n')
        (app / "src/lib.zn").rename(app / "src/main.zn")
        vendor = app / "vendor"
        vendor.mkdir()
        package = vendor / "kit.zpkg"
        manifest = app / "Zeno.toml"
        installed_manifest = manifest.read_text()
        manifest.write_text(installed_manifest.replace("vendor/kit.zpkg", "../producer/kit"))
        expected = b"first\nsecond\nthird\nok\n"
        _, _, reference = build(exe, app, root / "source-reference", False, True)
        assert subprocess.check_output([reference], cwd=root) == expected
        manifest.write_text(installed_manifest)
        shutil.rmtree(src)
        published.rename(package)
        # Every new instance must use HIR; the publisher ships no parser input.
        assert not list(vendor.rglob("*.zti"))
        assert not list(vendor.rglob("*.zn"))
        search_cache = root / "discovery-cache"
        query = json.loads(subprocess.check_output(
            [exe, "search", app, "kit.lib", "--deps", "--cache-dir", search_cache], cwd=root))
        assert query["coverage"]["status"] == "complete", query["coverage"]
        assert any(row["importPath"] == "kit.lib.pair" and "pair<" in row["signature"]
                   for row in query["items"]), query["items"]
        assert not any(row["symbol"] == "kit.lib.helper" for row in query["items"])
        assert not any(p.is_file() for p in search_cache.rglob("*"))
        subprocess.run([exe, "check", app, "--cache-dir", root / "check"], cwd=root, check=True)
        for release in (False, True):
            _, stats, binary = build(exe, app, root / ("release" if release else "dev"), release, False)
            assert stats["packages_reused"] >= 2, stats
            if launcher.is_file():
                assert (stats["packages_reused"], stats["packages_compiled"],
                        stats["package_objects_compiled"]) == (6, 0, 0), stats
            assert subprocess.check_output([binary], cwd=root) == expected
        objects = list((package / "objects").rglob("*.zobj"))
        assert objects
        for obj in objects:
            obj.unlink()
        bad = subprocess.run([exe, "build", app, "--cache-dir", root / "bad-cache",
                              "-o", root / "bad"], cwd=root, capture_output=True)
        assert bad.returncode and b"kit" in bad.stderr and not (root / "bad").exists(), bad.stderr
        assert not list(vendor.rglob("build"))
        print("PASS: relocated source-free library, transitive dependency, generic, modes and missing code")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path, required=True)
    verify(parser.parse_args().compiler.resolve())
