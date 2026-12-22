#!/usr/bin/env python3
"""End-to-end incremental, API and code generation tests. Requires a built zeno."""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def run(args, expected=0, env=None):
    proc = subprocess.run(args, cwd=ROOT, env=env, capture_output=True, text=True, timeout=180)
    if proc.returncode != expected:
        raise AssertionError((args, proc.returncode, proc.stdout, proc.stderr))
    return proc


def api_cases(zeno, root):
    pkg = root / "api"
    (pkg / "src").mkdir(parents=True)
    manifest = (ROOT / "compiler/Zeno.toml").read_text().replace(
        '"zeno"', '"probe"').replace('"application"', '"library"')
    (pkg / "Zeno.toml").write_text(manifest)
    src = pkg / "src/sample.zn"
    for before, after, fragment in (
        ("pub fun pick(a: Text, b: Text) -> Text from a { return a }",
         "pub fun pick(a: Text, b: Text) -> Text from a, b { return a }", "from a, b"),
        ("pub fun compute(x: I32) -> I32 { return x }",
         "pub fun compute(x: I32) -> I32 { return x + 1 }", '"Panic"'),
    ):
        src.write_text(before + "\n")
        run([zeno, "api", pkg, "--update"])
        run([zeno, "check", pkg])
        src.write_text(after + "\n")
        changed = run([zeno, "check", pkg, "--format", "json"], 1)
        assert "E0312" in changed.stdout, changed
        run([zeno, "api", pkg, "--update"])
        assert fragment in (pkg / "Zeno.api").read_text()
        run([zeno, "check", pkg])
    src.write_text(after + "\n@NoPanic\nfun caller(x: I32) -> I32 { return compute(x) }\n")
    assert "E0306" in run([zeno, "check", pkg, "--format", "json"], 1).stdout


def builds(zeno, root):
    src = root / "app.zn"
    cache = root / "cache dir"
    dest = root / "product"
    script = root / "clang"
    log = root / "calls"
    env = dict(os.environ, REAL_CLANG=os.environ.get("ZENO_LLVM_CLANG", "clang"),
               CALL_LOG=str(log))
    script.write_text('#!/bin/sh\necho call >> "$CALL_LOG"\nexec "$REAL_CLANG" "$@"\n')
    script.chmod(0o755)
    args = [zeno, "build", src, "--changed", "--cache-dir", cache, "--timings",
            "--explain-rebuild", "--format", "json", "--clang", script, "-o", dest]
    src.write_text('use std.io\nfun main() { io.println("one") }\n')
    first = run(args, env=env)
    assert "timing llvm" in first.stderr and not first.stdout, first
    hit = run(args, env=env)
    assert "objects=0 links=0" in hit.stderr and not hit.stdout, hit
    assert len(log.read_text().splitlines()) == 1
    assert run([dest]).stdout == "one\n"
    src.write_text(src.read_text().replace("one", "two"))
    run(args, env=env)
    assert run([dest]).stdout == "two\n"
    dest.write_bytes(b"bad product")
    run(args, env=env)
    assert run([dest]).stdout == "two\n"
    dest.unlink()
    run(args, env=env)
    assert run([dest]).stdout == "two\n"
    next((cache / "receipts-v1").iterdir()).write_bytes(b"bad receipt")
    run(args, env=env)
    assert len(log.read_text().splitlines()) == 5
    assert run([dest]).stdout == "two\n"
    src.write_text("fun main(\n")
    assert run(args, expected=1, env=env).stdout
    assert len(log.read_text().splitlines()) == 5


def backend_cases(zeno, root):
    src = root / "reach.zn"
    src.write_text('use std.io\nfun deadHelper() { io.println("dead") }\n'
                   'fun liveHelper() { io.println("live") }\nfun main() { liveHelper() }\n')
    ir = root / "reach.ll"
    run([zeno, "build", src, "--emit", "llvm-ir", "-o", ir])
    text = ir.read_text()
    assert "deadHelper" not in text and "liveHelper" in text
    for invalid in ("0", "33", "12345678901234567890", "x"):
        run([zeno, "build", src, "--jobs", invalid], 2)
    dest = root / "dev"
    args = [zeno, "build", src, "--explain-rebuild", "--cache-dir", root / "parallel", "-o", dest]
    serial = run([*args, "--jobs=1"])
    assert "objects=1 links=1" in serial.stderr
    assert run([dest]).stdout == "live\n"
    parallel = run([*args, "--jobs", "2"])
    clang = shutil.which(os.environ.get("ZENO_LLVM_CLANG", "clang"))
    if clang and Path(clang).with_name("llvm-split").is_file():
        assert "objects=2 links=1" in parallel.stderr, parallel
    assert run([dest]).stdout == "live\n"
    # Removing a definition must never suppress diagnostics from its body.
    src.write_text(src.read_text().replace('io.println("dead")', 'unknownName()'))
    assert run(args, 1).stderr


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--compiler", type=Path, required=True)
    zeno = parser.parse_args().compiler.resolve()
    (ROOT / "out").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT / "out") as temp:
        root = Path(temp)
        api_cases(zeno, root)
        builds(zeno, root)
        backend_cases(zeno, root)
    print("PASS: public API, cache invalidation, output integrity and diagnostics")


if __name__ == "__main__":
    main()
