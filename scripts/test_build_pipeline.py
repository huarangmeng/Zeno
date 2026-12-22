#!/usr/bin/env python3
"""End-to-end incremental, API and code generation tests. Requires a built zeno."""
from __future__ import annotations

import argparse
import json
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
        run([zeno, "check", pkg, "--changed"])
        src.write_text(after + "\n")
        changed = run([zeno, "check", pkg, "--format", "json"], 1)
        assert "E0312" in changed.stdout, changed
        assert run([zeno, "check", pkg, "--changed", "--format", "json"], 1).stdout == changed.stdout
        run([zeno, "api", pkg, "--update"])
        assert fragment in (pkg / "Zeno.api").read_text()
        run([zeno, "check", pkg])
    src.write_text(after + "\n@NoPanic\nfun caller(x: I32) -> I32 { return compute(x) }\n")
    assert "E0306" in run([zeno, "check", pkg, "--format", "json"], 1).stdout

    # Public summary must record constant values, supertraits, generic defaults
    # and const parameter types, declaration annotations, and impl selection.
    base_source = (
        "pub const LIMIT: I32 = 7\n"
        "pub interface Base {}\n"
        "pub interface Extra {}\n"
        "pub interface Derived: Base {}\n"
        "pub struct Pair<T = I32> { pub value: T }\n"
        "pub struct Buf<const N: I32> { value: I32 }\n"
        "pub interface Marker {}\n"
        "pub struct Local { pub value: I32 }\n"
        "impl Marker for Local {}\n"
        "pub fun old() -> I32 { return 1 }\n"
    )
    src.write_text(base_source)
    run([zeno, "api", pkg, "--update"])
    run([zeno, "check", pkg])
    api_text = (pkg / "Zeno.api").read_text()
    assert 'signature "LIMIT = I32 := 7"' in api_text, api_text
    assert "Derived : probe.sample.Base" in api_text, api_text
    assert "Pair<T = I32>" in api_text, api_text
    assert "Buf<const N: I32>" in api_text, api_text
    assert "impl probe.sample.Marker for probe.sample.Local" in api_text, api_text
    for variant in (
        base_source.replace("LIMIT: I32 = 7", "LIMIT: I32 = 8"),
        base_source.replace("Derived: Base", "Derived: Base, Extra"),
        base_source.replace("Pair<T = I32>", "Pair<T = I64>"),
        base_source.replace("Buf<const N: I32>", "Buf<const N: I64>"),
        base_source.replace("{ value: I32 }", "{ value: I64 }"),
        base_source.replace("impl Marker for Local {}\n", ""),
        base_source.replace("pub fun old()", "@Deprecated(\"use new\")\npub fun old()"),
    ):
        src.write_text(variant)
        changed_api = run([zeno, "check", pkg, "--format", "json"], 1)
        assert "E0312" in changed_api.stdout, variant
        # --changed uses the body query cache and must still report the API change.
        assert run([zeno, "check", pkg, "--changed", "--format", "json"], 1).stdout == changed_api.stdout
    src.write_text(base_source)
    run([zeno, "check", pkg])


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
    assert "zeno rebuild: receipt-missing" in first.stderr, first
    for stage in ("resolve", "cache", "sema", "mir", "llvm", "toolchain"):
        assert f"timing {stage}" in first.stderr, first
    hit = run(args, env=env)
    assert "objects=0 links=0" in hit.stderr and not hit.stdout, hit
    assert "timing sema" not in hit.stderr and "timing toolchain" not in hit.stderr, hit
    assert len(log.read_text().splitlines()) == 1
    assert run([dest]).stdout == "one\n"
    # Re-writing identical bytes must still reuse: only content matters, not mtimes.
    src.write_text('use std.io\nfun main() { io.println("one") }\n')
    assert "objects=0 links=0" in run(args, env=env).stderr
    assert len(log.read_text().splitlines()) == 1
    src.write_text(src.read_text().replace("one", "two"))
    rebuild = run(args, env=env)
    assert "zeno rebuild: input-changed|" in rebuild.stderr, rebuild
    assert run([dest]).stdout == "two\n"
    dest.write_bytes(b"bad product")
    damaged = run(args, env=env)
    assert "zeno rebuild: output-modified" in damaged.stderr, damaged
    assert run([dest]).stdout == "two\n"
    dest.unlink()
    missing = run(args, env=env)
    assert "zeno rebuild: output-missing" in missing.stderr, missing
    assert run([dest]).stdout == "two\n"
    next((cache / "receipts-v1").iterdir()).write_bytes(b"bad receipt")
    corrupt = run(args, env=env)
    assert "zeno rebuild: receipt-corrupt" in corrupt.stderr, corrupt
    assert len(log.read_text().splitlines()) == 5
    assert run([dest]).stdout == "two\n"
    # The same reuse path covers non-executable emit products.
    ir = root / "app.ll"
    ir_args = [zeno, "build", src, "--emit", "llvm-ir", "--cache-dir", cache,
               "--timings", "--explain-rebuild", "--format", "json", "-o", ir]
    run(ir_args, env=env)
    ir_hit = run(ir_args, env=env)
    assert "objects=0 links=0" in ir_hit.stderr and not ir_hit.stdout, ir_hit
    assert ir.read_text()
    obj = root / "app.o"
    obj_args = [zeno, "build", src, "--emit", "obj", "--cache-dir", cache,
                "--explain-rebuild", "--format", "json", "--clang", script, "-o", obj]
    run(obj_args, env=env)
    calls_after_obj = len(log.read_text().splitlines())
    obj_hit = run(obj_args, env=env)
    assert "objects=0 links=0" in obj_hit.stderr, obj_hit
    assert len(log.read_text().splitlines()) == calls_after_obj
    assert obj.is_file() and obj.stat().st_size > 0
    src.write_text("fun main(\n")
    assert run(args, expected=1, env=env).stdout
    assert len(log.read_text().splitlines()) == calls_after_obj


def backend_cases(zeno, root):
    src = root / "reach.zn"
    src.write_text('use std.io\nfun deadHelper() { io.println("dead") }\n'
                   'fun liveHelper() { io.println("live") }\nfun main() { liveHelper() }\n')
    ir = root / "reach.ll"
    run([zeno, "build", src, "--emit", "llvm-ir", "-o", ir])
    failure = run([zeno, "build", src, "--emit", "llvm-ir", "--format", "json",
                   "-o", ir / "unwritable.ll"], 1)
    assert json.loads(failure.stdout)["code"] == "E0902"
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


def object_cache(zeno, root):
    clang = shutil.which(os.environ.get("ZENO_LLVM_CLANG", "clang"))
    if not clang or not Path(clang).with_name("llvm-split").is_file():
        print("SKIP: object cache needs llvm-split adjacent to clang")
        return
    src = root / "local.zn"
    dest = root / "grouped"
    cache = root / "group cache"
    args = [zeno, "build", src, "--jobs", "4", "--cache-dir", cache, "--explain-rebuild",
            "--timings", "--format", "json", "-o", dest]
    src.write_text('use std.io\nfun local() -> I32 { return 1 }\n'
                   'fun main() { if local() == 1 { io.println("yes") } }\n')
    first = run(args)
    assert "objects=4 links=1 reused=0" in first.stderr, first
    assert run([dest]).stdout == "yes\n"
    assert "objects=0 links=0" in run(args).stderr
    src.write_text(src.read_text().replace("return 1", "return 2"))
    edit = run(args)
    assert "objects=1 links=1 reused=3" in edit.stderr, edit
    assert not run([dest]).stdout
    dest.unlink()
    link = run(args)
    assert "objects=0 links=1" in link.stderr and "timing sema" not in link.stderr, link
    assert not run([dest]).stdout
    dest.write_bytes(b"damaged grouped product")
    relinked = run(args)
    assert "objects=0 links=1" in relinked.stderr and "timing sema" not in relinked.stderr, relinked
    assert not run([dest]).stdout
    # Corrupt one of the objects common to both versions.
    plans = [json.loads(p.read_bytes())["objects"] for p in (cache / "links-v1").iterdir()]
    common = set(plans[0]).intersection(*plans[1:])
    (cache / "objects-v1" / common.pop()).write_bytes(b"truncated")
    dest.unlink()
    repaired = run(args)
    assert "objects=1 links=1 reused=3" in repaired.stderr, repaired
    assert not run([dest]).stdout


def function_cache(zeno, root):
    src = root / "effects.zn"
    cache = root / "check cache"
    base = [zeno, "check", src, "--format", "json", "--cache-dir", cache]
    args = [*base, "--changed", "--explain-rebuild"]
    # The reused bridge must retain its edge to leaf, even on a second hit.
    before = ("fun leaf(x: I32) -> I32 { return x }\n"
              "fun bridge(x: I32) -> I32 { return leaf(x) }\n"
              "@NoPanic\nfun guarded(x: I32) -> I32 { return bridge(x) }\n"
              "fun main() { let _ = guarded(7) }\n")
    src.write_text(before)
    assert "reused=0" in run(args).stderr
    assert "reused=3" in run(args).stderr
    src.write_text(before.replace("return x }", "return (x) }"))
    assert "reused=2" in run(args).stderr
    src.write_text(before.replace("return x }", "return x + 1 }"))
    changed = run(args, 1)
    assert "reused=2" in changed.stderr and "E0306" in changed.stdout, changed
    assert changed.stdout == run(base, 1).stdout
    src.write_text(before.replace("return x }", 'return "bad" }'))
    broken = run(args, 1)
    assert broken.stdout == run(base, 1).stdout
    src.write_text(before.replace("leaf(x: I32)", "leaf(x: Bool)"))
    signature = run(args, 1)
    assert "reused=0" in signature.stderr and signature.stdout == run(base, 1).stdout
    src.write_text(before)
    for entry in (cache / "checks-v1").iterdir():
        entry.write_bytes(b"bad data")
    assert "reused=0" in run(args).stderr
    # A newly failing recursive group must reach the annotated caller.
    cycle = before.replace("return x }", "if x == 0 { return x }\n    return bridge(x) }")
    src.write_text(cycle)
    run(args)
    src.write_text(cycle.replace("return x }", "return x + 1 }"))
    recursive = run(args, 1)
    assert "E0306" in recursive.stdout and recursive.stdout == run(base, 1).stdout

    # Generic instantiation must still run. Changes to constants, layouts and
    # the name environment invalidate all recorded bodies.
    template = ("const ceiling: I32 = 3\n"
                "struct Pair { x: I32 }\n"
                "fun identity<T>(x: T) -> T { return x }\n"
                "fun wrap(x: I32) -> I32 { return identity(x) }\n"
                "fun get() -> I32 { return ceiling }\n"
                "fun main() { let _ = wrap(get()) }\n")
    src.write_text(template)
    run(args)
    assert "reused=2" in run(args).stderr
    for text in (template.replace("= 3", "= 4"), template.replace("Pair { x: I32", "Pair { x: I64"),
                 template + "fun newCandidate() -> I32 { return 1 }\n"):
        src.write_text(text)
        assert "reused=0" in run(args).stderr
    src.write_text(template.replace("return ceiling", "return missing()"))
    assert run(args, 1).stdout == run(base, 1).stdout
    src.write_text(src.read_text() + "fun missing() -> I32 { return ceiling }\n")
    assert "reused=0" in run(args).stderr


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
        object_cache(zeno, root)
        function_cache(zeno, root)
    print("PASS: public API, reachability, object and body reuse, invalidation and diagnostics")


if __name__ == "__main__":
    main()
