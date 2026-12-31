#!/usr/bin/env python3
"""End-to-end incremental, API and code generation tests. Requires a built zeno."""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import platform
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import threading

ROOT = Path(__file__).resolve().parents[1]
_THREAD_STATE = threading.local()


def run(args, expected=0, env=None, stats_json=None):
    cache_dir = getattr(_THREAD_STATE, "cache_dir", None)
    if cache_dir is not None or stats_json is not None:
        merged = dict(os.environ if env is None else env)
        if cache_dir is not None:
            merged.setdefault("ZENO_CACHE_DIR", cache_dir)
            merged.setdefault("ZENO_DAEMON_DIR", str(Path(cache_dir).parent / "daemons"))
        if stats_json is not None:
            merged["ZENO_STATS_JSON"] = str(stats_json)
        env = merged
    proc = subprocess.run(args, cwd=ROOT, env=env, capture_output=True, text=True, timeout=180)
    if proc.returncode != expected:
        raise AssertionError((args, proc.returncode, proc.stdout, proc.stderr))
    return proc


def package_unit_dependencies(zeno, root):
    """Exercise all three scopes using distinct package names and local aliases."""
    pkg, helper = root / "subject", root / "helper"
    for directory in (pkg / "src", pkg / "tests", pkg / "benchmark", helper / "src"):
        directory.mkdir(parents=True)
    owner = '[package]\nname = "subject"\nkind = "library"\n'
    prod = '[dependencies]\ncore = "builtin"\n'
    test = '[tests.dependencies]\nfixture = { path = "../helper" }\n'
    bench = '[benchmark.dependencies]\ninputs = { path = "../helper" }\n'
    manifest = pkg / "Zeno.toml"
    manifest.write_text(owner + prod + test + bench)
    (helper / "Zeno.toml").write_text('[package]\nname = "dataset"\nkind = "library"\n')
    (helper / "src/data.zn").write_text('pub fun length() -> I32 { return 3 }\n')
    src = pkg / "src/data.zn"
    original = 'pub fun count() -> I32 { return 3 }\n'
    src.write_text(original)
    tests = pkg / "tests/data.zn"
    tests.write_text('use subject.data.count\nuse fixture.data.length\nexample sizes { expect count() == length() }\n')
    workload = pkg / "benchmark/size.zn"
    workload.write_text('use inputs.data.length\npub fun size() -> I32 { return length() }\n')
    (pkg / "benchmark/nested").mkdir()
    (pkg / "benchmark/nested/read.zn").write_text('use benchmark.size.size\npub fun read() -> I32 { return size() }\n')
    cache = ["--cache-dir", root / "cache"]

    def check(args, error=None, stats_json=None):
        proc = run([zeno, *args, *cache], 1 if error else 0, stats_json=stats_json)
        if error:
            assert error in proc.stderr, proc

    check(["test", pkg])
    check(["benchmark", "check", pkg])
    manifest.write_text(owner + prod + test + bench.replace("../helper", "../missing"))
    check(["check", pkg])
    check(["test", pkg])
    check(["benchmark", "check", pkg], "dependency path does not exist")
    manifest.write_text(owner + prod + test + bench)
    for cmd, file, alias in ((["test", pkg], tests, "inputs"),
                             (["benchmark", "check", pkg], workload, "fixture"),
                             (["test", pkg], tests, "core"),
                             (["test", pkg], src, "fixture"),
                             (["benchmark", "check", pkg], src, "inputs")):
        before = file.read_text()
        file.write_text(f"use {alias}.data\n" + before)
        check(cmd, f"unknown package or dependency '{alias}'")
        file.write_text(before)
    # Production consumers never follow an upstream library's development edges.
    manifest.write_text(owner + prod + test.replace("../helper", "../missing") + bench)
    consumer = root / "consumer"
    (consumer / "src").mkdir(parents=True)
    (consumer / "Zeno.toml").write_text('[package]\nname = "client"\n[dependencies]\nlib = { path = "../subject" }\n')
    (consumer / "src/main.zn").write_text('use lib.data.count\npub fun main() -> I32 { return count() }\n')
    check(["build", consumer, "-o", root / "client"])
    stats = root / "warm.json"
    manifest.write_text(owner + prod + test.replace("../helper", "../stillMissing") + bench)
    check(["build", consumer, "-o", root / "client"], stats_json=stats)
    assert json.loads(stats.read_text())["cache_hit_kind"] == "build-hit", stats.read_text()


def compiler_manifest_template(name, kind="application"):
    lines = [
        ln for ln in (ROOT / "compiler/engine/Zeno.toml").read_text().splitlines(keepends=True)
        if "path =" not in ln
    ]
    text = "".join(lines).replace('"compiler"', f'"{name}"')
    if kind is not None:
        text = text.replace('kind = "library"', f'kind = "{kind}"')
    return text


def api_cases(zeno, root):
    pkg = root / "api"
    (pkg / "src").mkdir(parents=True)
    manifest = compiler_manifest_template("probe", kind="library")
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
        run([zeno, "check", pkg])
        src.write_text(after + "\n")
        changed = run([zeno, "check", pkg, "--json"], 1)
        assert "E0312" in changed.stdout, changed
        assert run([zeno, "check", pkg, "--json"], 1).stdout == changed.stdout
        run([zeno, "api", pkg, "--update"])
        assert fragment in (pkg / "Zeno.api").read_text()
        run([zeno, "check", pkg])
    src.write_text(after + "\n@NoPanic\nfun caller(x: I32) -> I32 { return compute(x) }\n")
    assert "E0306" in run([zeno, "check", pkg, "--json"], 1).stdout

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
        "pub interface Tag<X> {}\n"
        "impl<T: Tag<Text>> Marker for Pair<T> {}\n"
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
    assert "impl<T: probe.sample.Tag<core.slice.Text>>" in api_text, api_text
    for variant in (
        base_source.replace("LIMIT: I32 = 7", "LIMIT: I32 = 8"),
        base_source.replace("Derived: Base", "Derived: Base, Extra"),
        base_source.replace("Pair<T = I32>", "Pair<T = I64>"),
        base_source.replace("Buf<const N: I32>", "Buf<const N: I64>"),
        base_source.replace("{ value: I32 }", "{ value: I64 }"),
        base_source.replace("impl Marker for Local {}\n", ""),
        base_source.replace("T: Tag<Text>", "T: Tag<I32>"),
        base_source.replace("pub fun old()", "@Deprecated(\"use new\")\npub fun old()"),
    ):
        src.write_text(variant)
        changed_api = run([zeno, "check", pkg, "--json"], 1)
        assert "E0312" in changed_api.stdout, variant
        # Incremental check uses the body query cache and must still report the API change.
        assert run([zeno, "check", pkg, "--json"], 1).stdout == changed_api.stdout
    src.write_text(base_source)
    run([zeno, "check", pkg])

    summary = pkg / "Zeno.api"
    summary.unlink()
    run([zeno, "check", pkg])
    missing = run([zeno, "api", pkg, "--json"], 1)
    assert "E0312" in missing.stdout and "is missing" in missing.stdout, missing
    # A directory entry can exist but still be unreadable as an API summary.
    summary.mkdir()
    for command in ("check", "api"):
        unreadable = run([zeno, command, pkg, "--json"], 1)
        assert "E0312" in unreadable.stdout and "cannot read public API summary" in unreadable.stdout, unreadable


def environment_lookup(zeno, root):
    source = root / "checkedEnvironment.zn"
    program = root / "checkedEnvironment"
    source.write_text(
        "use std.env\n"
        "use std.io.IoError\n"
        "fun main() -> I32 {\n"
        '    if !(env.tryVar("ZENO_TEST_ENV_ABSENT") is Ok(None)) { return 1 }\n'
        '    match env.tryVar("ZENO_TEST_ENV_EMPTY") {\n'
        "        Ok(Some(value)) => { if value.len() != 0 { return 2 } }\n"
        "        _ => return 3\n"
        "    }\n"
        "    let legacy = env.args()\n"
        '    if legacy.len() != 3 || legacy.at(2).view() != "tail" { return 4 }\n'
        '    if legacy.at(1).view() != "" { return 5 }\n'
        "    match env.tryArgs() {\n"
        "        Ok(args) => {\n"
        '            if args.len() != 3 || args.at(1).view() != "" || args.at(2).view() != "tail" { return 6 }\n'
        "        }\n"
        "        Err(IoError.InvalidUtf8) => return 7\n"
        "        Err(_) => return 8\n"
        "    }\n"
        "    return 0\n"
        "}\n"
    )
    run([zeno, "build", source, "-o", program])
    env = dict(os.environ)
    env.pop("ZENO_TEST_ENV_ABSENT", None)
    env["ZENO_TEST_ENV_EMPTY"] = ""
    run([program, "", "tail"], env=env)
    if os.name == "posix":
        run([program, b"\xff", "tail"], 7, env=env)
        malformed = run([zeno, b"\xff"], 2)
        assert "command-line arguments must be valid UTF-8" in malformed.stderr, malformed


def console_writes(zeno, root):
    source = root / "checkedConsole.zn"
    program = root / "checkedConsole"
    source.write_text(
        "use std.io\n"
        "@NoAlloc @NoPanic\n"
        "fun main() -> I32 {\n"
        '    let out = io.writeStdout("out")\n'
        '    let err = io.writeStderr("err")\n'
        "    if out is Err(io.IoError.Closed) { return 1 }\n"
        "    if err is Err(io.IoError.Closed) { return 2 }\n"
        "    if out is Ok(_) && err is Ok(_) { return 0 }\n"
        "    return 3\n"
        "}\n"
    )
    run([zeno, "build", source, "-o", program])
    captured = run([program])
    assert captured.stdout == "out" and captured.stderr == "err", captured
    if os.name == "posix":
        with open(os.devnull, "rb") as unwritable:
            for stream, expected in (("stdout", 1), ("stderr", 2)):
                proc = subprocess.run([program], cwd=ROOT, timeout=30,
                                      **{stream: unwritable})
                assert proc.returncode == expected, (stream, proc.returncode)
    for stream, expected in (("stdout", 1), ("stderr", 2)):
        reader, writer = os.pipe()
        os.close(reader)
        with os.fdopen(writer, "wb") as broken:
            proc = subprocess.run([program], cwd=ROOT, timeout=30,
                                  **{stream: broken})
            assert proc.returncode == expected, (stream, proc.returncode)


def file_short_writes(zeno, root):
    if os.name != "posix":
        return
    import resource

    source = root / "fileShortWrites.zn"
    program = root / "fileShortWrites"
    paths = [root / name for name in ("direct.bin", "buffered.bin", "whole.bin", "atomic.bin")]
    direct, buffered, whole, atomic = (json.dumps(str(path)) for path in paths)
    paths[3].write_bytes(b"old")
    source.write_text(
        "use std.buffered.BufWriter\n"
        "use std.fs\n"
        "use std.io.File\n"
        "fun main() -> I32 {\n"
        f"    var file = match File.create({direct}) {{ Ok(f) => move f, Err(_) => return 1 }}\n"
        '    if file.write("abcdefgh".asBytes()) is Ok(count) {\n'
        "        if count != 4 { return 2 }\n"
        "    } else { return 3 }\n"
        '    if file.write("efgh".asBytes()) is Ok(_) { return 4 }\n'
        f"    var inner = match File.create({buffered}) {{ Ok(f) => move f, Err(_) => return 5 }}\n"
        "    var writer = BufWriter.withCapacity(move inner, 8)\n"
        '    if writer.writeAll("abcdefgh".asBytes()) is Err(_) { return 6 }\n'
        "    if writer.flush() is Ok(_) { return 7 }\n"
        "    if writer.buffered() != 4 { return 8 }\n"
        f'    if fs.writeText({whole}, "abcdefgh") is Ok(_) {{ return 9 }}\n'
        f'    if fs.writeAtomic({atomic}, "abcdefgh".asBytes()) is Ok(_) {{ return 10 }}\n'
        "    return 0\n"
        "}\n"
    )
    run([zeno, "build", source, "-o", program])

    def cap_file_size():
        resource.setrlimit(resource.RLIMIT_FSIZE, (4, 4))

    # Python ignores SIGXFSZ. Keep that disposition so write reports EFBIG.
    proc = subprocess.run([program], cwd=ROOT, preexec_fn=cap_file_size,
                          restore_signals=False, timeout=30)
    assert proc.returncode == 0, proc
    assert [path.read_bytes() for path in paths] == [b"abcd", b"abcd", b"abcd", b"old"]


def builds(zeno, root):
    src = root / "app.zn"
    cache = root / "cache dir"
    dest = root / "product"
    script = root / "clang"
    log = root / "calls"
    env = dict(os.environ, REAL_CLANG=os.environ.get("ZENO_LLVM_CLANG", "clang"),
               CALL_LOG=str(log), ZENO_LLVM_CLANG=str(script),
               ZENO_DEBUG_BACKEND="clang", ZENO_DEBUG_STATIC="1")
    script.write_text('#!/bin/sh\necho call >> "$CALL_LOG"\nexec "$REAL_CLANG" "$@"\n')
    script.chmod(0o755)
    args = [zeno, "build", src, "--cache-dir", cache, "--timings",
            "--explain-rebuild", "--json", "-o", dest]
    src.write_text('use std.io\nfun main() { io.println("one") }\n')
    first = run(args, env=env)
    assert "timing llvm" in first.stderr and not first.stdout, first
    assert "zeno rebuild: receipt-missing" in first.stderr, first
    for stage in ("resolve", "cache", "sema", "mir", "llvm", "toolchain"):
        assert f"timing {stage}" in first.stderr, first
    hit = run(args, env=env)
    assert "objects=0 links=0" in hit.stderr and not hit.stdout, hit
    assert "timing resolve" not in hit.stderr, hit
    assert "timing sema" not in hit.stderr and "timing toolchain" not in hit.stderr, hit
    calls_after_cold = len(log.read_text().splitlines())
    assert calls_after_cold >= 1
    assert run([dest]).stdout == "one\n"
    # Re-writing identical bytes must still reuse: only content matters, not mtimes.
    src.write_text('use std.io\nfun main() { io.println("one") }\n')
    assert "objects=0 links=0" in run(args, env=env).stderr
    assert len(log.read_text().splitlines()) == calls_after_cold
    src.write_text(src.read_text().replace("one", "two"))
    rebuild = run(args, env=env)
    assert "zeno rebuild: input-changed|" in rebuild.stderr, rebuild
    assert "zeno package std hit" in rebuild.stderr, rebuild
    calls_after_edit = len(log.read_text().splitlines())
    assert calls_after_edit == calls_after_cold + 2, (calls_after_cold, calls_after_edit)
    assert run([dest]).stdout == "two\n"
    dest.write_bytes(b"bad product")
    damaged = run(args, env=env)
    assert "objects=0 links=1" in damaged.stderr or "zeno rebuild: output-modified" in damaged.stderr, damaged
    assert run([dest]).stdout == "two\n"
    dest.unlink()
    missing = run(args, env=env)
    assert "objects=0 links=1" in missing.stderr or "zeno rebuild: output-missing" in missing.stderr, missing
    assert run([dest]).stdout == "two\n"
    calls_before_corrupt = len(log.read_text().splitlines())
    next((cache / "build" / "snapshots").glob("b_*.zsnap")).write_bytes(b"bad receipt")
    corrupt = run(args, env=env)
    assert "zeno rebuild: receipt-corrupt" in corrupt.stderr, corrupt
    # 6.3: all objects hit cache and existing output binary matches verified link inputs -> 0 clang calls!
    assert "objects=0 links=0" in corrupt.stderr, corrupt
    assert len(log.read_text().splitlines()) == calls_before_corrupt
    assert run([dest]).stdout == "two\n"
    # The same reuse path covers non-executable emit products.
    ir = root / "app.ll"
    ir_args = [zeno, "build", src, "--emit", "llvm-ir", "--cache-dir", cache,
               "--timings", "--explain-rebuild", "--json", "-o", ir]
    run(ir_args, env=env)
    ir_hit = run(ir_args, env=env)
    assert "objects=0 links=0" in ir_hit.stderr and not ir_hit.stdout, ir_hit
    assert ir.read_text()
    obj = root / "app.o"
    obj_args = [zeno, "build", src, "--emit", "obj", "--cache-dir", cache,
                "--explain-rebuild", "--json", "-o", obj]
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
    failure = run([zeno, "build", src, "--emit", "llvm-ir", "--json",
                   "-o", ir / "unwritable.ll"], 1)
    assert json.loads(failure.stdout)["code"] == "E0902"
    text = ir.read_text()
    assert "deadHelper" not in text and "liveHelper" in text
    for invalid in ("0", "33", "12345678901234567890", "x"):
        run([zeno, "build", src, "--jobs", invalid], 2)
    dest = root / "debug"
    args = [zeno, "build", src, "--explain-rebuild", "--cache-dir", root / "parallel", "-o", dest]
    serial = run([*args, "--jobs=1"])
    assert "objects=1 links=1" in serial.stderr
    assert run([dest]).stdout == "live\n"
    parallel = run([*args, "--jobs", "2"])
    assert "objects=2 links=1" in parallel.stderr, parallel
    assert "split_ns=" not in parallel.stderr, parallel
    assert run([dest]).stdout == "live\n"
    # Removing a definition must never suppress diagnostics from its body.
    src.write_text(src.read_text().replace('io.println("dead")', 'unknownName()'))
    assert run(args, 1).stderr


def foreign_callback_abi(zeno, root):
    source = root / "foreignCallbackAbi.zn"
    output = root / "foreignCallbackAbi.ll"
    source.write_text(
        "use core.ffi.{CFunction, CPointer}\n"
        "type CFlag = CFunction<fun(Bool) -> Bool>\n"
        "fun invert(value: Bool) -> Bool { return !value }\n"
        "pub fun callback() -> CFlag { return invert as CFlag }\n"
        '@Export("foreign_slot")\n'
        'trust extern "C" fun rawSymbol() -> CPointer<U8>\n'
        "pub fun symbolAddress() -> CPointer<U8> { return rawSymbol as CPointer<U8> }\n"
    )
    run([zeno, "build", source, "--emit", "llvm-ir", "-o", output])
    ir = output.read_text()
    adapter = re.search(
        r"define internal zeroext i1 (@\.zeno\.c\.invoke\.\d+)\(i1 zeroext %a0\) \{"
        r"\n  %r = call i1 @\S+\(i1 %a0\)\n  ret i1 %r\n\}", ir,
    )
    assert adapter and (
        f"ret ptr {adapter[1]}" in ir or f"store ptr {adapter[1]}," in ir
    ), output
    assert "ret ptr @foreign_slot" in ir or "store ptr @foreign_slot," in ir, output


def aligned_closure_environment(zeno, root):
    source = root / "alignedCapture.zn"
    output = root / "alignedCapture.ll"
    source.write_text(
        'use core.mem.CachePadded\n'
        'fun main() {\n'
        '    let value: CachePadded<U64> = CachePadded { value: 42 }\n'
        '    let read = || [move value] { let _ = value.value }\n'
        '    read()\n'
        '}\n'
    )
    run([zeno, "build", source, "--emit", "llvm-ir", "-o", output])
    ir = output.read_text()
    align = 128 if 'target triple = "aarch64-apple-darwin"' in ir else 64
    assert f"@runtime.alloc.allocate(i64 {2 * align}, i64 {align})" in ir, output
    guard = re.search(
        rf"(%\w+) = call ptr @runtime\.alloc\.allocate\(i64 {2 * align}, i64 {align}\)(?:, !dbg !\d+)?\n"
        r"  (%\w+) = icmp eq ptr \1, null(?:, !dbg !\d+)?\n"
        r"  br i1 \2, label %closure\.oom\.(\d+), label %closure\.ready\.\3(?:, !dbg !\d+)?\n"
        r"closure\.oom\.\3:\n(?P<failure>.*?)closure\.ready\.\3:",
        ir, re.S,
    )
    assert guard and "call void @runtime.panic.oomAbort(" in guard["failure"], output
    assert "unreachable" in guard["failure"], output

    # The capture type fits on its own; the function pointer makes the
    # synthesized environment too large.
    output.unlink()
    source.write_text(
        'pub fun useCapture(move data: Array<U8, 2305843009213693951>) {\n'
        '    let read = || [move data] { let _ = data.len() }\n'
        '    read()\n'
        '}\n'
    )
    failed = run([zeno, "build", source, "--emit", "llvm-ir", "--json",
                  "-o", output], 1)
    diagnostics = [json.loads(line) for line in failed.stdout.splitlines()]
    assert any(d["code"] == "E0704" and d["primarySpan"]["startLine"] == 2
               for d in diagnostics), failed
    assert not output.exists(), failed


def overflowing_object_layouts(zeno, root):
    source = root / "oversized.zn"
    output = root / "oversized.ll"
    for declarations, target in (
        ("", "Array<U64, 4611686018427387904>"),
        ("", "Array<Array<U64, 134217728>, 2147483648>"),
        ("", "Array<U8, 2305843009213693952>"),
        ("struct Large { bytes: Array<U8, 2305843009213693951>, word: U64 }\n", "Large"),
    ):
        source.write_text(
            "use core.mem.sizeOf\n"
            + declarations
            + f"pub fun byteSize() -> USize {{ return sizeOf::<{target}>() }}\n"
        )
        failed = run([zeno, "build", source, "--emit", "llvm-ir", "--json",
                      "-o", output], 1)
        diagnostics = [json.loads(line) for line in failed.stdout.splitlines()]
        assert any(d["code"] == "E0704" and d["category"] == "layout" for d in diagnostics), failed
        assert "zeno panic" not in failed.stderr and not output.exists(), failed


def panic_diagnostics(zeno, root):
    src = root / "panicMessage.zn"
    src.write_text(
        'use std.io.println\n'
        'fun message() -> Text {\n'
        '    println("message evaluated")\n'
        '    return "failure with UTF-8: 雪"\n'
        '}\n'
        'fun main() {\n'
        '    panic(message())\n'
        '}\n'
    )
    exe = root / "panic-message"
    run([zeno, "build", src, "-o", exe])
    result = subprocess.run([exe], cwd=ROOT, capture_output=True, text=True, timeout=15)
    assert result.returncode != 0, result
    assert result.stdout == "message evaluated\n", result
    assert "zeno panic: failure with UTF-8: 雪\n" in result.stderr, result
    assert "panicMessage.zn:7:5 in panicMessage.panicMessage.main" in result.stderr, result


def oom_strategies(zeno, root):
    pkg = root / "allocationFailure"
    (pkg / "src").mkdir(parents=True)
    (pkg / "src/main.zn").write_text(
        'use core.alloc.Layout\n'
        'use core.panic.oom\n'
        'fun main() { oom(Layout { size: 513, align: 64 }) }\n'
    )
    manifest = pkg / "Zeno.toml"
    template = compiler_manifest_template("allocationFailure")
    setup = {
        "abort": "zeno out of memory: size=513 alignment=64\n",
        "panic": "zeno panic: out of memory\n",
        "trap": "",
    }
    for strategy, expected in setup.items():
        manifest.write_text(template.replace('[oom]\nstrategy = "abort"', f'[oom]\nstrategy = "{strategy}"'))
        exe = pkg / f"oom-{strategy}"
        run([zeno, "build", pkg, "-o", exe])
        result = subprocess.run([exe], cwd=ROOT, capture_output=True, text=True, timeout=15)
        assert result.returncode != 0, result
        if expected:
            assert expected in result.stderr, result
            assert "src/main.zn:3:" in result.stderr, result
        else:
            assert result.stderr == "", result


def mutex_payload_oom(zeno, root):
    pkg = root / "mutexPayloadOom"
    (pkg / "src").mkdir(parents=True)
    (pkg / "src/main.zn").write_text(
        'use core.alloc.Layout\n'
        'use std.sync.Mutex\n'
        'fun onOom(layout: Layout) -> Never { loop {} }\n'
        'fun main() { let _ = Mutex.new(42 as U64) }\n'
    )
    manifest = pkg / "Zeno.toml"
    template = compiler_manifest_template("mutexPayloadOom")
    for strategy, target in (
        ("abort", "@runtime.panic.oomAbort("),
        ("panic", "@runtime.panic.abort("),
        ("trap", "@llvm.trap("),
        ("handler", "onOom"),
    ):
        config = f'[oom]\nstrategy = "{strategy}"'
        if strategy == "handler":
            config += '\nhandler = "main.onOom"'
        manifest.write_text(template.replace('[oom]\nstrategy = "abort"', config))
        output = pkg / f"{strategy}.ll"
        run([zeno, "build", pkg, "--emit", "llvm-ir", "-o", output])
        ir = output.read_text()
        fn_match = re.search(r"define[^\n]*@zeno_std_sync_Mutex_new_[0-9a-f]+\([^\n]*", ir)
        assert fn_match, output
        fn_start = fn_match.start()
        fn_end = ir.index("\n}\n", fn_start)
        body = ir[fn_start:fn_end]
        assert "call i32 @runtime.sync.mutexCreate(ptr " in body, body
        assert "call ptr @runtime.alloc.allocate(" in body, body
        release = "call i32 @runtime.sync.mutexDestroy(ptr "
        assert release in body and target in body and body.index(release) < body.index(target), body


def mutex_try_new_recovery(zeno, root):
    if os.name != "posix":
        return
    source = root / "mutexRecovery.zn"
    source.write_text(
        'use core.mem.CachePadded\n'
        'use std.sync.Mutex\n'
        'fun main() -> I32 {\n'
        '    let retained = Shared.new(String.from("protected"))\n'
        '    let payload = CachePadded { value: retained.clone() }\n'
        '    match move Mutex.tryNew(move payload) {\n'
        '        Ok(_) => { return 1 }\n'
        '        Err(original) => {\n'
        '            if original.value.view() != "protected" { return 2 }\n'
        '            if Shared.strongCount(retained) != 2 { return 3 }\n'
        '        }\n'
        '    }\n'
        '    return if Shared.strongCount(retained) == 1 { 0 } else { 4 }\n'
        '}\n'
    )
    ir_path = root / "mutexRecovery.ll"
    run([zeno, "build", source, "--emit", "llvm-ir", "-o", ir_path])
    ir = ir_path.read_text()
    fn_match = re.search(r"define[^\n]*@zeno_std_sync_Mutex_tryNew_[0-9a-f]+\([^\n]*", ir)
    assert fn_match, ir
    fn_start = fn_match.start()
    fn_end = ir.index("\n}\n", fn_start)
    fn_body = ir[fn_start:fn_end]
    create = re.search(r"%\w+ = call i32 @runtime\.sync\.mutexCreate\(ptr %[\w.]+\)", fn_body)
    allocate = re.search(r"%\w+ = call ptr @runtime\.alloc\.allocate\([^)]*\)", fn_body)
    destroy = re.search(r"%\w+ = call i32 @runtime\.sync\.mutexDestroy\(ptr %[\w.]+\)", fn_body)
    assert create and allocate and destroy, fn_body
    assert len(re.findall(r"@runtime\.sync\.mutexCreate\(", fn_body)) == 1
    assert len(re.findall(r"@runtime\.alloc\.allocate\(", fn_body)) == 1
    assert len(re.findall(r"@runtime\.sync\.mutexDestroy\(", fn_body)) == 1
    rt_dir_env = os.environ.get("ZENO_RUNTIME_DIR")
    rt_candidates = []
    if rt_dir_env:
        rt_candidates.append(Path(rt_dir_env) / "libzeno-runtime.a")
    rt_candidates.extend([zeno.parent / "libzeno-runtime.a", ROOT / "out/bootstrap/libzeno-runtime.a"])
    runtime = next(path for path in rt_candidates if path.is_file())
    clang = os.environ.get("ZENO_LLVM_CLANG", "clang")
    destroy_call = destroy.group(0)
    destroy_result = destroy_call.split(" = ", 1)[0]
    destroy_arg = re.search(r"ptr (%[\w.]+)\)$", destroy_call).group(1)
    # Count successful native destroys through the migrated implementation while leaving other allocations alone.
    observed = ir.replace(
        destroy_call,
        f"{destroy_result} = call i32 @test_mutex_destroy(ptr {destroy_arg})",
        1,
    ) + r'''
@test_released = private constant [9 x i8] c"released\00"
declare i32 @puts(ptr)
define internal i32 @test_mutex_destroy(ptr %handle) {
entry:
  %status = call i32 @runtime.sync.mutexDestroy(ptr %handle)
  %ok = icmp eq i32 %status, 0
  br i1 %ok, label %log, label %done
log:
  call i32 @puts(ptr @test_released)
  br label %done
done:
  ret i32 %status
}
'''
    create_call = create.group(0)
    create_result = create_call.split(" = ", 1)[0]
    allocate_call = allocate.group(0)
    allocate_result = allocate_call.split(" = ", 1)[0]
    for name, injected, output in (
        ("host", observed.replace(create_call, f"{create_result} = add i32 2, 0", 1), ""),
        ("payload", observed.replace(allocate_call, f"{allocate_result} = freeze ptr null", 1), "released\n"),
    ):
        ir_path.write_text(injected)
        exe = root / f"mutex-failure-{name}"
        run([clang, "-O0", ir_path, runtime, "-pthread", "-o", exe]
            + (["-ldl", "-lm"] if os.uname().sysname == "Linux" else []))
        result = run([exe])
        assert result.stdout == output, result


def failure_handlers(zeno, root):
    pkg = root / "failureHandlers"
    (pkg / "src").mkdir(parents=True)
    src = pkg / "src/main.zn"
    manifest = pkg / "Zeno.toml"
    template = compiler_manifest_template("failureHandlers")
    manifest.write_text(
        template.replace('[panic]\nstrategy = "abort"',
                         '[panic]\nstrategy = "handler"\nhandler = "main.onPanic"')
        .replace('[oom]\nstrategy = "abort"',
                 '[oom]\nstrategy = "handler"\nhandler = "failureHandlers.main.onOom"')
    )
    handlers = (
        'use alloc.vec.Vec\n'
        'use core.alloc.{ArenaAllocator, ArenaRef, Layout}\n'
        'use core.panic.{PanicInfo, oom}\n'
        'use core.raw.trapNow\n'
        'use core.traits.Iterator\n'
        'fun onPanic(info: PanicInfo) -> Never {\n'
        '    let location = info.location()\n'
        '    var stack = info.stack()\n'
        '    let captured = match stack.next() {\n'
        '        Some(frame) => frame.instructionPointer() != 0,\n'
        '        None => false,\n'
        '    }\n'
        '    if captured && info.message() == "雪" && location.file() == "src/main.zn" &&\n'
        '        location.function() == "failureHandlers.main.main" && location.line() > 0 {\n'
        '        trust { trapNow() }\n'
        '    }\n'
        '    loop {}\n'
        '}\n'
        'fun onOom(layout: Layout) -> Never {\n'
        '    if layout.size == 32 && layout.align == 8 { trust { trapNow() } }\n'
        '    loop {}\n'
        '}\n'
    )
    cases = {
        "panic": 'fun main() { panic("雪") }\n',
        "allocation": (
            'fun main() {\n'
            '    match move ArenaAllocator.withCapacity(16) {\n'
            '        Ok(arena) => { let _ = Vec::<U64, ArenaRef>.withCapacityIn(4, arena.handle()) }\n'
            '        Err(_) => loop {},\n'
            '    }\n'
            '}\n'
        ),
    }
    for case, body in cases.items():
        src.write_text(handlers + body)
        exe = pkg / case
        run([zeno, "build", pkg, "-o", exe])
        result = subprocess.run([exe], cwd=ROOT, capture_output=True, text=True, timeout=15)
        assert result.returncode < 0 and not result.stderr, result

    # Exit must be callable from either handler without introducing an
    # allocation or panic effect that would make the handler recursive.
    exit_handlers = (
        'use core.alloc.Layout\n'
        'use core.panic.{PanicInfo, oom}\n'
        'use std.process.exit\n'
        'fun onPanic(info: PanicInfo) -> Never { exit(72) }\n'
        'fun onOom(layout: Layout) -> Never {\n'
        '    if layout.size == 32 && layout.align == 8 { exit(73) }\n'
        '    exit(74)\n'
        '}\n'
    )
    for name, body, code in (
        ("panicExit", cases["panic"], 72),
        ("oomExit", 'fun main() { oom(Layout { size: 32, align: 8 }) }\n', 73),
    ):
        src.write_text(exit_handlers + body)
        exe = pkg / name
        run([zeno, "build", pkg, "-o", exe])
        result = run([exe], code)
        assert not result.stderr, result

    src.write_text(handlers.replace('fun onOom(layout: Layout) -> Never {',
                                    'fun onOom(layout: Layout) -> Never { return again(layout) }\n'
                                    'fun again(layout: Layout) -> Never {')
                   .replace('if layout.size == 32 && layout.align == 8 { trust { trapNow() } }',
                            'oom(layout)') + cases["panic"])
    result = run([zeno, "check", pkg], 1)
    assert "recursively trigger the same failure" in result.stderr, result

    src.write_text(exit_handlers.replace('use std.process.exit\n',
                                         'use std.process.exit\nuse std.sync.Mutex\n')
                   .replace('    exit(74)\n', '    let _ = Mutex.new(1)\n    exit(74)\n')
                   + cases["panic"])
    result = run([zeno, "check", pkg], 1)
    assert "recursively trigger the same failure" in result.stderr, result


def object_cache(zeno, root):
    src = root / "local.zn"
    dest = root / "grouped"
    cache = root / "group cache"
    args = [zeno, "build", src, "--jobs", "4", "--cache-dir", cache, "--explain-rebuild",
            "--timings", "--json", "-o", dest]
    src.write_text('use std.io\nfun local() -> I32 { return 1 }\n'
                   'fun main() { if local() == 1 { io.println("yes") } }\n')
    first = run(args)
    assert "objects=4 links=1 reused=0" in first.stderr, first
    assert "split_ns=" not in first.stderr, first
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
    # Corrupt unchanged root units and one object from each upstream stdlib package store
    # one by one and verify clean localized single-unit repair via ZLN3 (storeDir\tkey64).
    plans = [
        [line.strip() for line in p.read_text().splitlines()[2:] if line.strip() and not line.startswith("@arg\t")]
        for p in (cache / "build" / "links").glob("*.zlnk")
    ]
    common = sorted(set(plans[0]).intersection(*plans[1:]))
    root_store_str = str((cache / "build").resolve())
    root_entries = [e for e in common if str(Path(e.rsplit("\t", 1)[0]).resolve()) == root_store_str]
    pkg_entries_by_store = {}
    for e in common:
        s_dir = str(Path(e.rsplit("\t", 1)[0]).resolve())
        if s_dir != root_store_str and s_dir not in pkg_entries_by_store:
            pkg_entries_by_store[s_dir] = e
    if not pkg_entries_by_store:
        # Dev dylib mode: upstream packages are linked via cached `.dylib`/`.so` in deps/<pkg>/dylib.
        for pkg in ("core", "alloc", "std"):
            pkg_store = cache / "build" / "deps" / pkg
            zobjs = sorted((pkg_store / "objects").rglob("*.zobj"))
            assert zobjs, f"missing upstream .zobj for {pkg}"
            pkg_entries_by_store[str(pkg_store.resolve())] = f"{pkg_store.resolve()}\t{zobjs[0].stem}"
    assert len(root_entries) == 3 and len(pkg_entries_by_store) == 3, (root_entries, pkg_entries_by_store)
    repaired_root = 0
    repaired_pkg = 0
    for entry in root_entries + list(pkg_entries_by_store.values()):
        store_dir, key = entry.rsplit("\t", 1)
        (Path(store_dir) / "objects" / key[:2] / f"{key}.zobj").write_bytes(b"truncated")
        if str(Path(store_dir).resolve()) != root_store_str:
            for dylib_file in (Path(store_dir) / "dylib").glob("libzeno_pkg_*"):
                if dylib_file.is_dir():
                    shutil.rmtree(dylib_file)
                else:
                    dylib_file.unlink()
        dest.unlink()
        repaired = run(args)
        if "objects=1 links=1 reused=3" in repaired.stderr:
            repaired_root += 1
        elif "objects=0 links=1 reused=4" in repaired.stderr and "built (objects=1" in repaired.stderr:
            repaired_pkg += 1
        else:
            raise AssertionError((entry, repaired))
        assert not run([dest]).stdout
    assert repaired_root == 3 and repaired_pkg == 3, (repaired_root, repaired_pkg)


def incremental_ir_matches_clean(zeno, root):
    """Object reuse must agree with a clean build when the reachable graph or layout changes."""
    src = root / "main.zn"
    for i, (fields, init, expr, expected) in enumerate((
        ("x: I32", "x: 1", "s.x", 1),
        ("x: I32", "x: 2", "s.x", 2),
        ("x: I32", "x: 2", "inc(s.x)", 3),
        ("x: I32", "x: 3", "ident::<I32>(inc(s.x))", 4),
        ("pad: I64, x: I32", "pad: 0, x: 4", "ident::<I32>(inc(s.x))", 5),
        ("pad: I64, x: I32", "pad: 0, x: 6", "s.x", 6),
    )):
        src.write_text("use std.io\nfun inc(x: I32) -> I32 { return x + 1 }\n"
                       "fun ident<T>(x: T) -> T { return x }\n"
                       f"struct S {{ {fields} }}\nfun main() {{\nlet s = S {{ {init} }}\n"
                       f"let v = {expr}\nio.println(\"{{v}}\")\n}}\n")
        manifests = []
        for name in ("incremental", f"clean-{i}"):
            dest, manifest = root / name, root / (name + ".ir")
            run([zeno, "build", src, "--jobs", "4", "--cache-dir", root / (name + "-cache"),
                 "--ir-manifest", manifest, "-o", dest])
            assert run([dest]).stdout.strip() == str(expected)
            manifests.append(manifest.read_bytes())
        assert manifests[0] == manifests[1], f"incremental IR differs after edit {i}"


def parse_check_counts(stderr):
    match = re.search(r"zeno check rechecked=(\d+) reused=(\d+) instances=(\d+)", stderr)
    assert match, stderr
    return int(match.group(1)), int(match.group(2)), int(match.group(3))


def parse_sema_counts(stderr):
    match = re.search(r"zeno sema functions=(\d+) checked=(\d+) reused=(\d+) instances=(\d+)", stderr)
    assert match, stderr
    return int(match.group(1)), int(match.group(2)), int(match.group(3)), int(match.group(4))


def early_build_snapshot(zeno, root):
    pkg = root / "snapPkg"
    dep = root / "snapDep"
    cache = root / "snap cache"
    dest = root / "snapBin"
    (dep / "src").mkdir(parents=True)
    (dep / "Zeno.toml").write_text(
        '[package]\nname = "snapDep"\nversion = "0.1.0"\nkind = "library"\n'
        '[dependencies]\nstd = "builtin"\n'
    )
    (dep / "src" / "lib.zn").write_text("pub fun depValue() -> I32 { return 10 }\n")
    (pkg / "src").mkdir(parents=True)
    (pkg / "Zeno.toml").write_text(
        '[package]\nname = "snapPkg"\nversion = "0.1.0"\nkind = "application"\n'
        '[dependencies]\nstd = "builtin"\nsnapDep = { path = "../snapDep" }\n'
    )
    (pkg / "Zeno.lock").write_text(
        'version = 1\nroot = "snapPkg"\ncompiler = "zeno 0.3.0"\n\n'
        '[[package]]\nname = "snapPkg"\nversion = "0.1.0"\nsource = "path:."\n'
        'trust = []\ndependencies = [\n  { key = "snapDep", package = "snapDep" },\n]\n\n'
        '[[package]]\nname = "snapDep"\nversion = "0.1.0"\nsource = "path:../snapDep"\n'
        'trust = []\ndependencies = []\n'
    )
    (pkg / "src" / "main.zn").write_text(
        "use std.io\nuse snapDep.lib.depValue\n"
        'fun main() { let v = depValue()\n io.println("{v}") }\n'
    )
    args = [zeno, "build", pkg, "--cache-dir", cache, "--timings", "--explain-rebuild",
            "--json", "-o", dest]
    first = run(args)
    assert "timing resolve" in first.stderr, first
    assert run([dest]).stdout == "10\n"
    # P1.1: No-op build must verify snapshot and skip resolve/sema/codegen completely.
    hit = run(args)
    assert "objects=0 links=0" in hit.stderr, hit
    assert "timing resolve" not in hit.stderr and "timing sema" not in hit.stderr, hit
    # Adding a new source file must invalidate snapshot before resolve.
    extra = pkg / "src" / "extra.zn"
    extra.write_text("pkg fun helper() -> I32 { return 1 }\n")
    added = run(args)
    assert "zeno rebuild: input-added|" in added.stderr, added
    assert "objects=0 links=0" in run(args).stderr
    # Removing a source file must invalidate snapshot.
    extra.unlink()
    removed = run(args)
    assert "zeno rebuild: input-removed|" in removed.stderr, removed
    # Editing a dependency source file must invalidate snapshot.
    (dep / "src" / "lib.zn").write_text("pub fun depValue() -> I32 { return 20 }\n")
    dep_edit = run(args)
    assert "zeno rebuild: input-changed|" in dep_edit.stderr, dep_edit
    assert run([dest]).stdout == "20\n"
    # Editing manifest or lockfile must invalidate snapshot.
    (pkg / "Zeno.toml").write_text((pkg / "Zeno.toml").read_text() + "\n# manifest touch\n")
    manifest_edit = run(args)
    assert "zeno rebuild: manifest-changed|" in manifest_edit.stderr, manifest_edit
    (pkg / "Zeno.lock").write_text((pkg / "Zeno.lock").read_text() + "\n# lock touch\n")
    lock_edit = run(args)
    assert "zeno rebuild: lockfile-changed|" in lock_edit.stderr, lock_edit


def check_build_bridge(zeno, root):
    src = root / "bridge.zn"
    cache = root / "bridge cache"
    dest = root / "bridgeBin"
    source = (
        "use std.io\n"
        "fun alpha() -> I32 { return 11 }\n"
        "fun beta() -> I32 { return 22 }\n"
        "fun gamma() -> I32 { return 33 }\n"
        "fun id<T>(x: T) -> T { return x }\n"
        'fun main() { let sum = id(alpha()) + beta() + gamma()\n io.println("{sum}") }\n'
    )
    src.write_text(source)
    build_args = [zeno, "build", src, "--jobs", "4", "--cache-dir", cache,
                  "--explain-rebuild", "--timings", "--json", "-o", dest]
    check_args = [zeno, "check", src, "--cache-dir", cache,
                  "--explain-rebuild", "--json"]
    # 1. Cold Dev multi-unit build populates both objects/ and query-index/ + query-data/.
    b1 = run(build_args)
    assert "objects=4 links=1 reused=0" in b1.stderr, b1
    assert run([dest]).stdout == "66\n"
    # 2. check --changed immediately reuses build's query cache.
    c1 = run(check_args)
    _, c1_reused, c1_insts = parse_check_counts(c1.stderr)
    _, _, c1_sema_reused, _ = parse_sema_counts(c1.stderr)
    assert c1_reused > 400 and c1_insts > 0, c1
    # 3. Edit 1 private function body, run check --changed (rechecks only 1 extra function).
    src.write_text(source.replace("return 11", "return 100"))
    c2 = run(check_args)
    _, c2_reused, _ = parse_check_counts(c2.stderr)
    assert c2_reused == c1_reused - 1, (c1_reused, c2_reused, c2)
    # 4. Subsequent build reuses check's updated .qdb AND 3/4 object files.
    b2 = run(build_args)
    _, _, b2_sema_reused, _ = parse_sema_counts(b2.stderr)
    assert b2_sema_reused >= c1_sema_reused, b2
    assert "objects=1 links=1 reused=3" in b2.stderr, b2
    assert run([dest]).stdout == "155\n"
    # 5. P1.3 + 6.3: Insert an uncalled function before the existing declarations.
    # Stable DefId/InstanceId preserves all 4 unit content hashes -> 0 objects recompiled
    # AND unchanged ordered link inputs + verified output skip final linking (objects=0 links=0)!
    src.write_text(src.read_text().replace(
        "fun alpha()", "fun topInserted() -> I32 { return 999 }\nfun alpha()", 1
    ))
    b3 = run(build_args)
    assert "objects=0 links=0 reused=4" in b3.stderr, b3
    assert run([dest]).stdout == "155\n"
    # Verify 6.3 does NOT falsely skip linking when output binary is modified or deleted.
    dest.write_bytes(b"corrupted output")
    b4 = run(build_args)
    assert "objects=0 links=1" in b4.stderr, b4
    assert run([dest]).stdout == "155\n"


def function_cache(zeno, root):
    src = root / "effects.zn"
    cache = root / "check cache"
    base = [zeno, "check", src, "--json", "--cache-dir", cache]
    args = [*base, "--explain-rebuild"]
    # Row 1 + 4: Private body edit with early cutoff & inferred effect propagation.
    before = ("fun leaf(x: I32) -> I32 { return x }\n"
              "fun bridge(x: I32) -> I32 { return leaf(x) }\n"
              "@NoPanic\nfun guarded(x: I32) -> I32 { return bridge(x) }\n"
              "fun unrelated() -> I32 { return 42 }\n"
              "fun main() { let _ = guarded(7) + unrelated() }\n")
    src.write_text(before)
    rc0, r0, _ = parse_check_counts(run(args).stderr)
    # Precompiled core/alloc/std PackageArtifacts are reused even on the first cold check!
    assert r0 > 400 and rc0 == 5, (rc0, r0)
    warm_rechecked, base_reused, _ = parse_check_counts(run(args).stderr)
    assert base_reused == r0 + 5, (warm_rechecked, base_reused, r0)
    # Editing private body with unchanged signature rechecks ONLY leaf (callers reused!).
    src.write_text(before.replace("return x }", "return (x) }"))
    rc1, ru1, _ = parse_check_counts(run(args).stderr)
    assert ru1 == base_reused - 1 and rc1 == warm_rechecked + 1, (rc1, ru1, warm_rechecked, base_reused)
    # Inferred effect change propagates to @NoPanic guarded with identical JSON span.
    src.write_text(before.replace("return x }", "return x + 1 }"))
    changed = run(args, 1)
    _, ru_eff, _ = parse_check_counts(changed.stderr)
    assert ru_eff == base_reused - 1 and "E0306" in changed.stdout, changed
    assert changed.stdout == run(base, 1).stdout
    # Type error inside leaf matches cold check JSON identically.
    src.write_text(before.replace("return x }", 'return "bad" }'))
    broken = run(args, 1)
    assert broken.stdout == run(base, 1).stdout
    # Row 2: Signature change invalidates leaf & its caller bridge, while unrelated stays reused.
    src.write_text(before.replace("leaf(x: I32)", "leaf(x: Bool)"))
    signature = run(args, 1)
    _, ru_sig, _ = parse_check_counts(signature.stderr)
    assert ru_sig == base_reused - 2 and signature.stdout == run(base, 1).stdout, (ru_sig, base_reused, signature)
    # Corrupting query-index/ cache must fail closed for root functions while keeping package-artifacts intact.
    src.write_text(before)
    for entry in (cache / "query" / "query-index").glob("*.qidx"):
        entry.write_bytes(b"bad data")
    rc_corrupt, ru_corrupt, _ = parse_check_counts(run(args).stderr)
    assert ru_corrupt == r0 and rc_corrupt == 5, (rc_corrupt, ru_corrupt, r0)
    # P1.3: Inserting a new function at the top of the file shifts all Arena indices,
    # yet every existing function below retains its DefId and stays reused.
    src.write_text("fun insertedAtTop() -> I32 { return 99 }\n" + before)
    rc_top, ru_top, _ = parse_check_counts(run(args).stderr)
    assert ru_top == base_reused and rc_top == warm_rechecked + 1, (rc_top, ru_top, warm_rechecked, base_reused)

    # Recursive effect propagation must reach the annotated caller.
    cycle = before.replace("return x }", "if x == 0 { return x }\n    return bridge(x) }")
    src.write_text(cycle)
    run(args)
    src.write_text(cycle.replace("return x }", "return x + 1 }"))
    recursive = run(args, 1)
    assert "E0306" in recursive.stdout and recursive.stdout == run(base, 1).stdout

    # A reused leaf must preserve the destructor edge for its owned parameter.
    drop = ('use std.io.File\n'
            'fun discard(move file: File) {}\n'
            'fun bridge(move file: File) { panic("never returns") }\n'
            'fun unrelated() -> USize { return 1 }\n'
            '@NoBlock\nfun guarded(move file: File) { bridge(move file) }\n')
    src.write_text(drop)
    run(args)
    _, drop_reused, _ = parse_check_counts(run(args).stderr)
    assert drop_reused > 400
    invoked_drop = drop.replace('panic("never returns")', "discard(move file)")
    src.write_text(invoked_drop)
    changed = run(args, 1)
    _, ru_drop, _ = parse_check_counts(changed.stderr)
    assert ru_drop == drop_reused - 1 and "E0308" in changed.stdout, changed
    assert changed.stdout == run(base, 1).stdout
    src.write_text(invoked_drop.replace("return 1", "return false"))
    broken = run(args, 1)
    assert "E0301" in broken.stdout and broken.stdout == run(base, 1).stdout

    # Row 3: Return source `from` change invalidates borrow-checking caller while unrelated stays reused.
    from_src = (
        "fun pick(a: Text, b: Text) -> Text from a { return a }\n"
        'fun caller(x: Text) -> Text from x { let local = String.from("tmp")\n return pick(x, local.view()) }\n'
        "fun indep() -> I32 { return 7 }\n"
        'fun main() { let _ = caller("ok")\n let _ = indep() }\n'
    )
    src.write_text(from_src)
    run(args)
    _, from_reused, _ = parse_check_counts(run(args).stderr)
    src.write_text(from_src.replace("-> Text from a", "-> Text from a, b"))
    from_changed = run(args, 1)
    _, ru_from, _ = parse_check_counts(from_changed.stderr)
    assert ru_from == from_reused - 2, (ru_from, from_reused, from_changed)
    assert from_changed.stdout == run(base, 1).stdout

    # Rows 5, 6, 7, 8: Fine-grained invalidation for generics, struct layout, impl add/remove, const value.
    fine = (
        "const ceiling: I32 = 3\n"
        "struct Pair { x: I32 }\n"
        "impl Pair {\n"
        "    fun get(self) -> I32 { return self.x }\n"
        "}\n"
        "fun identity<T>(x: T) -> T { return x }\n"
        "fun wrap(x: I32) -> I32 { return identity(x) }\n"
        "fun usePair(p: Pair) -> I32 { return p.get() }\n"
        "fun readConst() -> I32 { return ceiling }\n"
        "fun indep() -> I32 { return 1 }\n"
        "fun main() { let p = Pair { x: 1 }\n let _ = wrap(readConst()) + usePair(p) + indep() }\n"
    )
    src.write_text(fine)
    run(args)
    _, fine_reused, fine_insts = parse_check_counts(run(args).stderr)
    assert fine_reused > 400 and fine_insts > 0
    # Row 8: Changing const value invalidates ONLY readConst (all other functions reused!).
    src.write_text(fine.replace("= 3", "= 4"))
    _, ru_const, _ = parse_check_counts(run(args).stderr)
    assert ru_const == fine_reused - 1, (ru_const, fine_reused)
    src.write_text(fine)
    run(args)
    # Row 5: Changing generic template body invalidates identity + wrap (using identity<I32>), not indep/readConst.
    src.write_text(fine.replace("fun identity<T>(x: T) -> T { return x }",
                                "fun identity<T>(x: T) -> T { let y = x\n return y }"))
    _, ru_gen, _ = parse_check_counts(run(args).stderr)
    assert ru_gen == fine_reused - 2, (ru_gen, fine_reused)
    src.write_text(fine)
    run(args)
    # Row 6: Changing struct field invalidates functions touching Pair layout, NOT indep/readConst/wrap.
    src.write_text(fine.replace("struct Pair { x: I32 }", "struct Pair { x: I64 }"))
    layout_fail = run(args, 1)
    _, ru_layout, _ = parse_check_counts(layout_fail.stderr)
    assert ru_layout > fine_reused - 6 and layout_fail.stdout == run(base, 1).stdout, (ru_layout, fine_reused, layout_fail)
    src.write_text(fine)
    run(args)
    # Row 7: Removing impl method invalidates usePair (method candidate set changed), NOT indep/readConst.
    src.write_text(fine.replace("impl Pair {\n    fun get(self) -> I32 { return self.x }\n}\n", ""))
    no_impl = run(args, 1)
    _, ru_impl, _ = parse_check_counts(no_impl.stderr)
    assert ru_impl > fine_reused - 5 and no_impl.stdout == run(base, 1).stdout, (ru_impl, fine_reused, no_impl)
    # Adding a previously missing function resolves negative name lookup accurately.
    src.write_text(fine.replace("return ceiling", "return missing()"))
    assert run(args, 1).stdout == run(base, 1).stdout
    src.write_text(src.read_text() + "fun missing() -> I32 { return ceiling }\n")
    assert run(args).returncode == 0


def interpolation(zeno, root):
    src = root / "interpolation.zn"
    dest = root / "interpolation"
    src.write_text('use std.io\nfun main() { let value = 42\n io.println("before {value} after") }\n')
    run([zeno, "build", src, "-o", dest])
    assert run([dest]).stdout == "before 42 after\n"
    for template, expected in (("tag: {value}", "tag: Zeno"), ("tag: {value:debug}", 'tag: "Zeno"')):
        src.write_text('use std.io\nfun main() { let value = "Zeno"\n io.println("' + template + '") }\n')
        run([zeno, "build", src, "-o", dest])
        assert run([dest]).stdout == expected + "\n"
    src.write_text('use std.io\nfun main() { io.println("before {{value}} after") }\n')
    run([zeno, "build", src, "-o", dest])
    assert run([dest]).stdout == "before {value} after\n"


def staged_diagnostics(zeno, root):
    src = root / "deferred.zn"
    src.write_text(
        "use std.task.{Executor, Scope}\n"
        "fun main() {\n"
        "    match Executor.withWorkerCount(1) {\n"
        "        Ok(_) => { let _ = Scope::<I32>.withCapacity(1) }\n"
        "        Err(_) => {}\n"
        "    }\n"
        "}\n"
    )
    run([zeno, "build", src, "-o", root / "concurrency", "--json"], 0)

    for intrinsic in ("panic", "oom"):
        src.write_text(f"use core.panic\nfun main() {{ let _ = panic.{intrinsic} }}\n")
        deferred = run([zeno, "build", src, "-o", root / "failure", "--json"], 1)
        diagnostics = [json.loads(line) for line in deferred.stdout.splitlines()]
        assert any(
            item.get("code") == "E9006"
            and item.get("isStaged") is True
            and item.get("feature") == "failure-function-value"
            for item in diagnostics
        ), deferred
        assert not (root / "failure").exists()

    src.write_text("fun update(mut value: I32) { value = 1 }\n"
                   "fun main() { let _ = update }\n")
    deferred = run([zeno, "build", src, "-o", root / "borrowCallback", "--json"], 1)
    diagnostics = [json.loads(line) for line in deferred.stdout.splitlines()]
    assert any(item["code"] == "E9009" and item["isStaged"]
               and item["feature"] == "borrowing-function-value" for item in diagnostics), deferred
    assert not (root / "borrowCallback").exists()


def hir_reachability_pruning(zeno, root):
    # P2.2: Verify HIR-level reachability prunes unreachable generics/bodies while
    # preserving all implicit deps (fn pointers, closures, dyn vtables, Destroy,
    # @Export, test filter) and all unreachable semantic/staged diagnostics.
    src = root / "hirReach.zn"
    ir = root / "hirReach.ll"
    dest = root / "hirReachBin"
    base_src = (
        "use core.panic\n"
        "use std.io\n"
        "interface Greeter {\n"
        "    fun tag(mut self) -> I32\n"
        "}\n"
        "struct HelloGreeter { base: I32 }\n"
        "impl Greeter for HelloGreeter {\n"
        "    fun tag(mut self) -> I32 { return self.base + 5 }\n"
        "}\n"
        "fun callGreeter(mut g: dyn Greeter) -> I32 { return g.tag() }\n"
        "struct Guard { token: Shared<I32> }\n"
        "@NoAlloc @NoPanic\n"
        "fun dropToken(move t: Shared<I32>) {}\n"
        "impl Guard {\n"
        "    destroy { let t = move self.token\n dropToken(move t) }\n"
        "}\n"
        "fun addTwo(x: I32) -> I32 { return x + 2 }\n"
        "struct Holder { cb: fun(I32) -> I32 }\n"
        "@Export(\"keep_exported_fn\")\n"
        "pub fun exportedTarget() -> I32 { return 77 }\n"
        "fun deadInner<T>(v: T) -> T { return v }\n"
        "fun deadBoxed<T>(v: T) -> T { return deadInner(v) }\n"
        "fun deadGenericCaller() -> I64 { return deadBoxed(99 as I64) }\n"
        "fun main() {\n"
        "    var g = HelloGreeter { base: 10 }\n"
        "    let vt = callGreeter(mut g)\n"
        "    let h = Holder { cb: addTwo }\n"
        "    let fp = (h.cb)(3)\n"
        "    let bias: I32 = 4\n"
        "    let cl = |v: I32| v + bias\n"
        "    let cv = cl(6)\n"
        "    let shared = Shared.new(42)\n"
        "    if true {\n"
        "        let guardVal = Guard { token: shared.clone() }\n"
        "        let _ = guardVal.token\n"
        "    }\n"
        "    let refs = Shared::<I32>.strongCount(shared)\n"
        "    io.println(\"{vt},{fp},{cv},{refs}\")\n"
        "}\n"
    )
    src.write_text(base_src)
    ir_run = run([zeno, "build", src, "--emit", "llvm-ir", "--timings", "-o", ir])
    ir_text = ir.read_text()
    assert "deadGenericCaller" not in ir_text, ir_text
    assert "deadBoxed" not in ir_text, ir_text
    assert "deadInner" not in ir_text, ir_text
    assert "keep_exported_fn" in ir_text, ir_text
    assert "dropToken" in ir_text, ir_text
    _, _, _, inst_count = parse_sema_counts(ir_run.stderr)
    assert inst_count < 80, (inst_count, ir_run.stderr)

    run([zeno, "build", src, "--jobs", "4", "--cache-dir", root / "reachCache", "-o", dest])
    assert run([dest]).stdout == "15,5,10,1\n"

    # Unreachable semantic & staged diagnostics must still fire.
    diag_cases = [
        ("fun deadTypeErr() -> I32 { return true }\n", "E0301"),
        ("fun genericPanic<T>(x: T) -> T { let _ = 1 / 0\n return x }\n"
         "@NoPanic\nfun deadNoPanic() -> I32 { return genericPanic(1) }\n", "E0306"),
        ("@Derive(Clone)\nstruct BadClone { x: I32 }\nimpl BadClone { destroy {} }\n"
         "fun deadClone(a: BadClone) -> BadClone { return a.clone() }\n", "E0601"),
        ("struct InnerNoHash { x: I32 }\n@Derive(Hash)\nstruct BadHash { inner: InnerNoHash }\n"
         "fun deadHash(a: BadHash) -> U64 { return a.hash() }\n", "E0601"),
        ("fun deadPanicVal() { let _ = panic.panic }\n", "E9006"),
    ]
    for snippet, code in diag_cases:
        src.write_text(base_src + snippet)
        failed = run([zeno, "build", src, "--json", "-o", root / "deadFail"], 1)
        diags = [json.loads(line) for line in failed.stdout.splitlines() if line.strip()]
        assert any(d.get("code") == code for d in diags), (code, snippet, failed)

    # Filtered test run prunes unselected examples and succeeds cleanly.
    test_src = root / "filteredTests.zn"
    test_src.write_text(
        "fun helper<T>(x: T) -> T { return x }\n"
        "example alphaCase { expect helper(1) == 1 }\n"
        "example betaCase { expect helper(2 as I64) == 2 }\n"
    )
    filtered = run([zeno, "test", test_src, "--filter", "alphaCase", "--timings"])
    assert "1 passed; 0 failed" in filtered.stdout, filtered
    _, _, _, test_insts = parse_sema_counts(filtered.stderr)
    assert test_insts < 32, (test_insts, filtered.stderr)


def multi_package_direct_units(zeno, root):
    # P2.1: Multi-package workspace with thin root + large path dep activates
    # direct 8-unit codegen automatically without --jobs and without llvm-split.
    dep = root / "bigDep"
    pkg = root / "thinApp"
    cache = root / "multiPkgCache"
    dest = root / "thinAppBin"
    (dep / "src").mkdir(parents=True)
    (dep / "Zeno.toml").write_text(
        '[package]\nname = "bigDep"\nversion = "0.1.0"\nkind = "library"\n'
        '[dependencies]\nstd = "builtin"\n'
    )
    dep_lines = [f"pub fun f{i}() -> I32 {{ return {i} }}" for i in range(132)]
    dep_lines.append("pub fun total() -> I32 { return f0() + f1() + f131() }")
    dep_file = dep / "src" / "lib.zn"
    dep_file.write_text("\n".join(dep_lines) + "\n")
    (pkg / "src").mkdir(parents=True)
    (pkg / "Zeno.toml").write_text(
        '[package]\nname = "thinApp"\nversion = "0.1.0"\nkind = "application"\n'
        '[dependencies]\nstd = "builtin"\nbigDep = { path = "../bigDep" }\n'
    )
    (pkg / "Zeno.lock").write_text(
        'version = 1\nroot = "thinApp"\ncompiler = "zeno 0.3.0"\n\n'
        '[[package]]\nname = "thinApp"\nversion = "0.1.0"\nsource = "path:."\n'
        'trust = []\ndependencies = [\n  { key = "bigDep", package = "bigDep" },\n]\n\n'
        '[[package]]\nname = "bigDep"\nversion = "0.1.0"\nsource = "path:../bigDep"\n'
        'trust = []\ndependencies = []\n'
    )
    (pkg / "src" / "main.zn").write_text(
        "use std.io\nuse bigDep.lib.total\n"
        'fun main() { let v = total()\n io.println("{v}") }\n'
    )
    args = [zeno, "build", pkg, "--cache-dir", cache, "--explain-rebuild", "--timings", "-o", dest]
    cold = run(args)
    assert "zeno package bigDep built (objects=8)" in cold.stderr, cold
    assert "objects=1 links=1 reused=0" in cold.stderr, cold
    assert "split_ns=" not in cold.stderr, cold
    assert run([dest]).stdout == "132\n"
    dep_file.write_text(dep_file.read_text().replace("return 131", "return 200"))
    inc = run(args)
    # With package-level separate compilation & decoupled 8-unit bigDep, editing bigDep's private
    # impl rebuilds only 1 of bigDep's 8 units while thinApp reuses its root object (pure relink!).
    assert "zeno package bigDep built (objects=1 reused=7)" in inc.stderr, inc
    assert "objects=0 links=1 reused=1" in inc.stderr, inc
    assert run([dest]).stdout == "201\n"


def p3_telemetry_and_stats(zeno, root):
    # P3.0: Every compile emits & persists per-stage structured telemetry under <cache>/stats-v1/
    # and distinguishes functions_checked from functions_materialized.
    src = root / "telApp"
    (src / "src").mkdir(parents=True)
    (src / "Zeno.toml").write_text(
        '[package]\nname = "telApp"\nversion = "0.1.0"\nkind = "application"\n'
        '[dependencies]\nstd = "builtin"\n'
    )
    fn_lines = [f"pub fun f{i}(x: I32) -> I32 {{ return x + {i} }}" for i in range(132)]
    live_calls = " + ".join([f"f{i}({i})" for i in range(12)] + ["f131(3)"])
    fn_lines.append(f"pub fun main() -> I32 {{ return {live_calls} }}")
    main_zn = src / "src" / "main.zn"
    main_zn.write_text("\n".join(fn_lines) + "\n")
    cache = root / "telCache"
    out_bin = root / "telBin"
    stats_cold = root / "cold.stats.json"
    stats_inc = root / "inc.stats.json"

    r1 = run([zeno, "build", src, "--jobs", "4", "--cache-dir", cache,
              "--timings", "-o", out_bin], stats_json=stats_cold)
    assert "zeno compile stats" in r1.stderr, r1
    assert (cache / "build" / "stats" / "build-last.json").is_file()
    assert (cache / "build" / "stats" / "build-last.txt").is_file()

    st1 = json.loads(stats_cold.read_text())
    required = [
        "files_discovered", "files_parsed", "modules_resolved", "declarations_rebuilt",
        "functions_checked", "functions_materialized", "instances_created",
        "queries_validated", "queries_loaded", "cache_bytes_read", "cache_bytes_written",
        "objects_compiled", "link_time", "stages_ns",
    ]
    for key in required:
        assert key in st1, (key, st1)
    assert st1["schema_version"] == 1
    assert st1["command"] == "build"
    assert st1["objects_compiled"] == 16, st1
    assert st1["link_time"] > 0, st1
    assert st1["cache_bytes_written"] > 0, st1

    # `zeno cache stats` reads the persisted last run cleanly in both JSON and text format.
    st_cli = json.loads(run([zeno, "cache", "stats", "--cache-dir", cache, "--json"]).stdout)
    assert st_cli["command"] == "build" and st_cli["objects_compiled"] == 16, st_cli
    st_txt = run([zeno, "cache", "stats", "--cache-dir", cache]).stdout
    assert "files:" in st_txt and "functions:" in st_txt, st_txt

    # Edit 1 function: ItemTree early-cutoff avoids rebuilding declarations, and
    # position-independent BodyMir restores peer functions in the dirty unit with
    # zero AST/HIR re-materialization while reusing semantic checks.
    main_zn.write_text(main_zn.read_text().replace("return x + 131", "return x + 231"))
    run([zeno, "build", src, "--jobs", "4", "--cache-dir", cache,
         "-o", out_bin], stats_json=stats_inc)
    st2 = json.loads(stats_inc.read_text())
    assert st2["files_parsed"] == 1, st2
    assert st2["declarations_rebuilt"] == 0, st2
    assert st2["objects_compiled"] == 1 and st2["objects_reused"] == 15, st2
    assert st2["functions_checked"] == 1, st2
    assert st2["functions_materialized"] == 0, st2
    assert st2["functions_reused"] > 500, st2


def p3_incremental_summaries_and_dep_index(zeno, root):
    # P3.1 FileSummary + P3.2 ModuleSummary + P3.3 Reverse DependencyIndex & Tarjan SCC.
    dep = root / "depLib"
    (dep / "src").mkdir(parents=True)
    (dep / "Zeno.toml").write_text(
        '[package]\nname = "depLib"\nversion = "0.1.0"\nkind = "library"\n'
        '[dependencies]\nstd = "builtin"\n'
    )
    dep_file = dep / "src" / "math.zn"
    dep_file.write_text(
        "fun depPriv(x: I32) -> I32 { return x + 10 }\n"
        "pub fun depAdd(x: I32) -> I32 { return depPriv(x) }\n"
    )

    app = root / "p3App"
    (app / "src").mkdir(parents=True)
    (app / "Zeno.toml").write_text(
        '[package]\nname = "p3App"\nversion = "0.1.0"\nkind = "application"\n'
        '[dependencies]\nstd = "builtin"\ndepLib = { path = "../depLib" }\n'
    )
    (app / "Zeno.lock").write_text(
        'version = 1\nroot = "p3App"\ncompiler = "zeno 0.3.0"\n\n'
        '[[package]]\nname = "p3App"\nversion = "0.1.0"\nsource = "path:."\n'
        'trust = []\ndependencies = [\n  { key = "depLib", package = "depLib" },\n]\n\n'
        '[[package]]\nname = "depLib"\nversion = "0.1.0"\nsource = "path:../depLib"\n'
        'trust = []\ndependencies = []\n'
    )
    token_zn = app / "src" / "token.zn"
    parser_zn = app / "src" / "parser.zn"
    layout_zn = app / "src" / "layout.zn"
    backend_zn = app / "src" / "backend.zn"
    indep_zn = app / "src" / "indep.zn"
    gen_zn = app / "src" / "gen.zn"
    rec_zn = app / "src" / "rec.zn"
    main_zn = app / "src" / "main.zn"

    token_zn.write_text(
        "pub const K: I32 = 1 + 2\n"
        "pub struct Token { pub kind: I32 }\n"
        "pub fun makeTok(k: I32) -> Token { return Token { kind: k +% K } }\n"
    )
    parser_zn.write_text(
        "use p3App.token.{Token, makeTok}\n"
        "fun helperPriv(x: I32) -> I32 { return x +% 1 }\n"
        "pub fun parseOne(x: I32) -> Token { return makeTok(helperPriv(x)) }\n"
    )
    layout_zn.write_text(
        "pub struct BoxLayout { pub size: I32 }\n"
        "pub fun defaultLayout() -> BoxLayout { return BoxLayout { size: 8 } }\n"
    )
    backend_zn.write_text(
        "use p3App.layout.{BoxLayout, defaultLayout}\n"
        "pub fun emit(v: I32) -> I32 { let l = defaultLayout()\n return v +% l.size }\n"
    )
    indep_zn.write_text(
        "fun leafE(x: I32) -> I32 { return x +% 5 }\n"
        "pub fun entryD(x: I32) -> I32 { return leafE(x) }\n"
    )
    gen_zn.write_text(
        "pub fun wrapVal<T>(x: T) -> T { return x }\n"
        "pub fun useWrap(v: I32) -> I32 { return wrapVal(v) }\n"
    )
    rec_zn.write_text(
        "@NoPanic\n"
        "pub fun recA(n: I32) -> I32 {\n"
        "    if n <= 0 { return 0 }\n"
        "    return recB(n -% 1)\n"
        "}\n"
        "@NoPanic\n"
        "pub fun recB(n: I32) -> I32 {\n"
        "    if n <= 0 { return 1 }\n"
        "    return recA(n -% 1)\n"
        "}\n"
    )
    main_zn.write_text(
        "use depLib.math.depAdd\n"
        "use p3App.parser.parseOne\n"
        "use p3App.backend.emit\n"
        "use p3App.indep.entryD\n"
        "use p3App.gen.useWrap\n"
        "use p3App.rec.recA\n"
        "@NoPanic\n"
        "pub fun checkChain(x: I32) -> I32 { return parseOne(x).kind }\n"
        "pub fun main() -> I32 {\n"
        "    return checkChain(1) +% emit(2) +% entryD(3) +% useWrap(4) +% recA(2) +% depAdd(5)\n"
        "}\n"
    )

    cache = root / "p3Cache"
    sj = root / "p3.stats.json"

    def check_stats(expected_rc=0):
        r = run([zeno, "check", app, "--cache-dir", cache,
                 "--json"], expected_rc, stats_json=sj)
        return r, json.loads(sj.read_text())

    # 1. Cold check builds upstream PackageArtifacts (`core`, `alloc`, `std`, `depLib`) and parses only p3App files.
    _, s_cold = check_stats(0)
    assert s_cold["packages_compiled"] == 5, s_cold
    assert s_cold["files_parsed"] < s_cold["files_discovered"], s_cold

    # 2. P3.1 + P3.2 + P3.3: Edit 1 private fn in parser.zn -> files_parsed=1, modules_resolved=1,
    #    queries_validated=1, functions_checked=1 (D/E & all other modules completely untouched!).
    parser_zn.write_text(
        "use p3App.token.{Token, makeTok}\n"
        "fun helperPriv(x: I32) -> I32 { return x +% 2 }\n"
        "pub fun parseOne(x: I32) -> Token { return makeTok(helperPriv(x)) }\n"
    )
    _, s_priv = check_stats(0)
    assert s_priv["files_parsed"] == 1, s_priv
    assert s_priv["modules_resolved"] == 1, s_priv
    assert s_priv["declarations_reused"] > 800, s_priv
    assert s_priv["functions_checked"] == 1, s_priv
    assert s_priv["queries_validated"] == 1, s_priv

    # 3. Comment-only edit -> files_parsed=1, functions_checked=0, queries_validated=0.
    parser_zn.write_text(
        "use p3App.token.{Token, makeTok}\n"
        "// pure comment edit\n"
        "fun helperPriv(x: I32) -> I32 { return x +% 2 }\n"
        "pub fun parseOne(x: I32) -> Token { return makeTok(helperPriv(x)) }\n"
    )
    _, s_cmt = check_stats(0)
    assert s_cmt["files_parsed"] == 1, s_cmt
    assert s_cmt["functions_checked"] == 0, s_cmt
    assert s_cmt["queries_validated"] == 0, s_cmt

    # 4. Evaluated-const early cutoff (1 + 2 -> 3): 0 consumer validations, 0 functions checked.
    token_zn.write_text(
        "pub const K: I32 = 3\n"
        "pub struct Token { pub kind: I32 }\n"
        "pub fun makeTok(k: I32) -> Token { return Token { kind: k +% K } }\n"
    )
    _, s_const = check_stats(0)
    assert s_const["files_parsed"] == 1, s_const
    assert s_const["functions_checked"] == 0, s_const
    assert s_const["queries_validated"] == 0, s_const

    # 5. Adding an unused public function causes 0 unrelated validations.
    layout_zn.write_text(
        "pub struct BoxLayout { pub size: I32 }\n"
        "pub fun defaultLayout() -> BoxLayout { return BoxLayout { size: 8 } }\n"
        "pub fun unusedHelper() -> I32 { return 77 }\n"
    )
    _, s_unused = check_stats(0)
    assert s_unused["files_parsed"] == 1, s_unused
    assert s_unused["functions_checked"] == 1, s_unused
    assert s_unused["queries_validated"] == 0, s_unused

    # 6. Struct layout change propagates strictly to layout consumers (layout + backend only).
    layout_zn.write_text(
        "pub struct BoxLayout { pub size: I32\n pub pad: I32 }\n"
        "pub fun defaultLayout() -> BoxLayout { return BoxLayout { size: 8, pad: 0 } }\n"
        "pub fun unusedHelper() -> I32 { return 77 }\n"
    )
    _, s_lay = check_stats(0)
    assert s_lay["files_parsed"] == 2, s_lay
    assert s_lay["functions_checked"] == 2, s_lay
    assert s_lay["queries_validated"] == 2, s_lay

    # 7. Mutual recursion SCC (recA <-> recB): editing recA without changing effects stops propagation.
    rec_zn.write_text(
        "@NoPanic\n"
        "pub fun recA(n: I32) -> I32 {\n"
        "    if n <= 0 { return 2 }\n"
        "    return recB(n -% 1)\n"
        "}\n"
        "@NoPanic\n"
        "pub fun recB(n: I32) -> I32 {\n"
        "    if n <= 0 { return 1 }\n"
        "    return recA(n -% 1)\n"
        "}\n"
    )
    _, s_scc = check_stats(0)
    assert s_scc["files_parsed"] == 1, s_scc
    assert s_scc["functions_checked"] == 1, s_scc
    assert s_scc["queries_validated"] == 1, s_scc

    # 8. Dependency package private impl edit rebuilds ONLY depLib's PackageArtifact;
    #    p3App's interface-stability cutoff reuses the entire root package (0 parsed, 0 checked!).
    dep_file.write_text(
        "fun depPriv(x: I32) -> I32 { return x + 20 }\n"
        "pub fun depAdd(x: I32) -> I32 { return depPriv(x) }\n"
    )
    _, s_dep = check_stats(0)
    assert s_dep["packages_compiled"] == 1 and s_dep["packages_reused"] == 4, s_dep
    assert s_dep["files_parsed"] == 0, s_dep
    assert s_dep["modules_resolved"] == 0, s_dep
    assert s_dep["functions_checked"] == 0, s_dep
    assert s_dep["queries_validated"] == 0, s_dep

    # 9. Effect propagation soundness: adding a panicking division in helperPriv must trigger E0306 on @NoPanic checkChain.
    parser_zn.write_text(
        "use p3App.token.{Token, makeTok}\n"
        "fun helperPriv(x: I32) -> I32 { return x / 0 }\n"
        "pub fun parseOne(x: I32) -> Token { return makeTok(helperPriv(x)) }\n"
    )
    r_eff, _ = check_stats(1)
    diags = [json.loads(line) for line in r_eff.stdout.splitlines() if line.strip()]
    assert any(d.get("code") == "E0306" for d in diags), r_eff


def sharded_cache_corruption_isolation(zeno, root):
    # Verify local shard corruption isolation across query-data/h, query-data/c,
    # file-index/blk, and module-summaries/blk: corrupting 1 shard must fall back
    # ONLY for that shard while clean shards stay reused and the corrupt shard heals.
    pkg = root / "shardPkg"
    (pkg / "src").mkdir(parents=True)
    (pkg / "Zeno.toml").write_text(
        '[package]\nname = "shardPkg"\nversion = "0.1.0"\nkind = "application"\n'
        '[dependencies]\nstd = "builtin"\n'
    )
    mod_count = 30
    imports = []
    calls = []
    for i in range(mod_count):
        mfile = pkg / "src" / f"mod{i}.zn"
        mfile.write_text(
            f"pub fun calc{i}(x: I32) -> I32 {{ return x +% {i} }}\n"
        )
        imports.append(f"use shardPkg.mod{i}.calc{i}")
        calls.append(f"calc{i}({i})")
    main_zn = pkg / "src" / "main.zn"
    main_zn.write_text(
        "\n".join(imports) + "\n"
        "pub fun main() -> I32 { return " + " +% ".join(calls) + " }\n"
    )
    cache = root / "shardCache"
    sj = root / "shard.stats.json"

    def run_check():
        run([zeno, "check", pkg, "--cache-dir", cache,
             "--json"], stats_json=sj)
        return json.loads(sj.read_text())

    # 1. Cold check populates semantic package-artifacts in query store and sharded caches for shardPkg's 31 modules.
    s_cold = run_check()
    assert s_cold["packages_compiled"] == 4, s_cold
    assert s_cold["files_parsed"] == mod_count + 1, s_cold
    q_cache = cache / "query"
    hot_shards = sorted((q_cache / "query-data" / "h").rglob("*.zqh"))
    cold_shards = sorted((q_cache / "query-data" / "c").rglob("*.zqc"))
    fi_shards = sorted((q_cache / "file-index" / "blk").rglob("*.zfs"))
    ms_shards = sorted((q_cache / "module-summaries" / "blk").rglob("*.zms"))
    assert len(hot_shards) >= 2 and len(cold_shards) >= 2, (len(hot_shards), len(cold_shards))
    assert len(fi_shards) >= 2 and len(ms_shards) >= 2, (len(fi_shards), len(ms_shards))

    # 2. Corrupt 1 Hot query shard (+ clear check snapshot + restart daemon so disk shard is read).
    for snap in (q_cache / "snapshots").glob("c_*.zsnap"):
        snap.unlink()
    hot_shards[0].write_bytes(b"corrupted hot shard")
    run([zeno, "daemon", "stop", pkg, "--cache-dir", cache])
    s_hot_corrupt = run_check()
    assert s_hot_corrupt["functions_reused"] > 200, s_hot_corrupt
    assert s_hot_corrupt["functions_checked"] > 0, s_hot_corrupt
    assert s_hot_corrupt["cache_shards_written"] > 0, s_hot_corrupt

    # 3. Corrupt 1 file-index shard (+ clear check snapshot + restart daemon so disk shard is read):
    #    only affected shard re-parses!
    for snap in (q_cache / "snapshots").glob("c_*.zsnap"):
        snap.unlink()
    fi_shards[0].write_bytes(b"corrupted file summary shard")
    run([zeno, "daemon", "stop", pkg, "--cache-dir", cache])
    s_fi_corrupt = run_check()
    assert s_fi_corrupt["files_summary_reused"] > 10, s_fi_corrupt
    assert 0 < s_fi_corrupt["files_parsed"] < s_fi_corrupt["files_discovered"], s_fi_corrupt

    # 4. Corrupt 1 module-summaries shard (+ clear check snapshot + restart daemon):
    #    only affected shard rebuilds decls!
    for snap in (q_cache / "snapshots").glob("c_*.zsnap"):
        snap.unlink()
    ms_shards[0].write_bytes(b"corrupted module summary shard")
    run([zeno, "daemon", "stop", pkg, "--cache-dir", cache])
    s_ms_corrupt = run_check()
    assert s_ms_corrupt["declarations_reused"] > 800, s_ms_corrupt
    assert 0 < s_ms_corrupt["declarations_rebuilt"] < 100, s_ms_corrupt
    assert 0 < s_ms_corrupt["files_parsed"] < s_ms_corrupt["files_discovered"], s_ms_corrupt


def cross_project_package_summaries_and_check_snapshot(zeno, root):
    # Verify:
    # 1. Zero-change `check --changed` hits `snapshots/c_*.zsnap` with 0 parsed & 0 bytes written.
    # 2. Brand-new Project B sharing the same cache immediately reuses `package-summaries/`
    #    for `core`/`alloc`/`std` on its very first cold compile (`files_parsed == 1`)!
    cache = root / "sharedCache"
    proj_a = root / "projA"
    proj_b = root / "projB"
    for p, name, msg in ((proj_a, "projA", "hello A"), (proj_b, "projB", "hello B")):
        (p / "src").mkdir(parents=True)
        (p / "Zeno.toml").write_text(
            f'[package]\nname = "{name}"\nversion = "0.1.0"\nkind = "application"\n'
            '[dependencies]\nstd = "builtin"\n'
        )
        (p / "src" / "main.zn").write_text(
            f'use std.io\npub fun main() {{ io.println("{msg}") }}\n'
        )
    sj = root / "cross.stats.json"

    # Cold Project A populates `query/package-artifacts/` + `query/snapshots/` without touching `build/`.
    run([zeno, "check", proj_a, "--cache-dir", cache], stats_json=sj)
    sa1 = json.loads(sj.read_text())
    assert sa1["packages_compiled"] == 4 and sa1["files_discovered"] > 20, sa1
    assert sa1["files_parsed"] <= 6 and sa1["functions_checked"] == 1, sa1
    assert sa1["declarations_rebuilt"] <= 4 and sa1["declarations_reused"] > 800, sa1
    assert len(list((cache / "query" / "package-artifacts").rglob("*.zpa"))) >= 4
    assert not (cache / "build").exists()

    # Warm zero-change Project A must hit check snapshot directly (0 parsed, 0 checked, 0 written!).
    run([zeno, "check", proj_a, "--cache-dir", cache], stats_json=sj)
    sa2 = json.loads(sj.read_text())
    assert sa2["cache_hit_kind"] == "check-hit", sa2
    assert sa2["files_parsed"] == 0, sa2
    assert sa2["functions_checked"] == 0, sa2
    assert sa2["cache_bytes_written"] == 0, sa2

    # First-ever COLD compile of Project B must reuse `core`/`alloc`/`std` PackageArtifacts!
    run([zeno, "check", proj_b, "--cache-dir", cache], stats_json=sj)
    sb1 = json.loads(sj.read_text())
    assert sb1["packages_compiled"] == 0 and sb1["packages_reused"] == 4, sb1
    assert sb1["package_summaries_reused"] >= 4, sb1
    assert sb1["files_summary_reused"] == sb1["files_discovered"] - 1, sb1
    assert sb1["modules_resolved"] == 1, sb1
    assert sb1["modules_summary_reused"] >= 20, sb1
    assert sb1["declarations_reused"] > 800, sb1
    assert sb1["functions_checked"] == 1, sb1


def cache_cli_status_and_prune(zeno, root):
    # Verify dual-domain `zeno cache status` and `zeno cache prune --scope ... --max-mb`.
    cache = root / "cliCache"
    src = root / "cliApp.zn"
    dest = root / "cliAppBin"
    src.write_text('use std.io\nfun main() { io.println("cache cli") }\n')
    run([zeno, "build", src, "--jobs", "4", "--cache-dir", cache, "-o", dest])

    status_json = json.loads(run([zeno, "cache", "status", "--cache-dir", cache, "--json"]).stdout)
    assert status_json["isolated_override"] is True, status_json
    build_dirs = {d["name"] for d in status_json["build"]["directories"]}
    for expected in ("snapshots", "artifact", "objects", "links", "deps", "stats"):
        assert expected in build_dirs, (expected, build_dirs)
    query_dirs = {d["name"] for d in status_json["query"]["directories"]}
    for expected in (
        "snapshots", "package-artifacts", "module-summaries", "file-index",
        "query-index", "query-data", "dependency-index", "stats",
    ):
        assert expected in query_dirs, (expected, query_dirs)
    assert status_json["total_files"] > 0 and status_json["total_bytes"] > 0, status_json

    status_text = run([zeno, "cache", "status", "--cache-dir", cache]).stdout
    assert "build cache:" in status_text and "query cache:" in status_text and "objects" in status_text, status_text

    # Scoped prune: pruning query must leave build objects untouched!
    build_before = status_json["build"]["total_bytes"]
    prune_q = json.loads(
        run([zeno, "cache", "prune", "--cache-dir", cache, "--scope", "query", "--max-mb", "0", "--json"]).stdout
    )
    assert prune_q["scope"] == "query" and prune_q["removed_files"] > 0, prune_q
    status_mid = json.loads(run([zeno, "cache", "status", "--cache-dir", cache, "--scope", "build", "--json"]).stdout)
    assert status_mid["build"]["total_bytes"] == build_before, (status_mid, build_before)

    prune_all = json.loads(
        run([zeno, "cache", "prune", "--cache-dir", cache, "--scope", "all", "--max-mb", "0", "--json"]).stdout
    )
    assert prune_all["removed_files"] > 0 and prune_all["removed_bytes"] > 0, prune_all
    assert prune_all["remaining_bytes"] < status_json["total_bytes"], (prune_all, status_json)


def separate_package_stdlib_cross_project_reuse(zeno, root):
    # Separate compilation of core -> alloc -> std across completely independent projects:
    # Project A builds core/alloc/std PackageArtifacts + .zobj once; brand-new Project B
    # reuses all 3 stdlib artifacts and precompiled objects on its very first cold build!
    cache = root / "sharedPkgCache"
    proj_a = root / "alphaApp"
    proj_b = root / "betaApp"
    for p, name, msg in ((proj_a, "alphaApp", "from-alpha"), (proj_b, "betaApp", "from-beta")):
        (p / "src").mkdir(parents=True)
        (p / "Zeno.toml").write_text(
            f'[package]\nname = "{name}"\nversion = "0.1.0"\nkind = "application"\n'
            '[dependencies]\nstd = "builtin"\n'
        )
        (p / "src" / "main.zn").write_text(
            f'use std.io\npub fun main() {{ io.println("{msg}") }}\n'
        )
    sj = root / "stdlib_reuse.stats.json"
    bin_a = root / "alphaBin"
    bin_b = root / "betaBin"

    run([zeno, "build", proj_a, "--cache-dir", cache, "-o", bin_a], stats_json=sj)
    sa = json.loads(sj.read_text())
    assert sa["packages_compiled"] == 4 and sa["packages_reused"] == 0, sa
    stdlib_objs = sa["package_objects_compiled"]
    assert stdlib_objs >= 3 and sa["package_objects_reused"] == 0, sa
    assert sa["functions_checked"] == 1 and sa["objects_compiled"] == 1, sa
    assert "package_compile" in sa["stages_ns"], sa
    assert run([bin_a]).stdout == "from-alpha\n"

    # Brand-new Project B first-ever cold build: 0 stdlib packages compiled, 3 reused!
    run([zeno, "build", proj_b, "--cache-dir", cache, "-o", bin_b], stats_json=sj)
    sb = json.loads(sj.read_text())
    assert sb["packages_compiled"] == 0 and sb["packages_reused"] == 4, sb
    assert sb["package_objects_compiled"] == 0 and sb["package_objects_reused"] == stdlib_objs, sb
    assert sb["functions_checked"] == 1 and sb["objects_compiled"] == 1, sb
    assert sb["files_parsed"] <= 6, sb
    assert run([bin_b]).stdout == "from-beta\n"


def separate_package_dep_interface_cutoff_and_propagation(zeno, root):
    # 3-tier dependency DAG: app -> service -> util -> std -> alloc -> core.
    # Verifies:
    #   1. Private impl edit in util: rebuilds ONLY util; service hits PackageArtifact cache;
    #      app has functions_checked == 0 & objects_compiled == 0 (pure relink!) and prints new value.
    #   2. Effect change in util (adds panicking division): propagates util -> service -> app (@NoPanic E0306).
    #   3. Struct layout change in util: invalidates util.interfaceFingerprint and updates service + app.
    #   4. Generic template body change in util: invalidates interfaceFingerprint and updates app's instantiation.
    cache = root / "depChainCache"
    util_dir = root / "util"
    svc_dir = root / "service"
    app_dir = root / "app"
    for d in (util_dir, svc_dir, app_dir):
        (d / "src").mkdir(parents=True)

    (util_dir / "Zeno.toml").write_text(
        '[package]\nname = "util"\nversion = "0.1.0"\nkind = "library"\n'
        '[dependencies]\nstd = "builtin"\n'
    )
    (svc_dir / "Zeno.toml").write_text(
        '[package]\nname = "service"\nversion = "0.1.0"\nkind = "library"\n'
        '[dependencies]\nstd = "builtin"\nutil = { path = "../util" }\n'
    )
    (app_dir / "Zeno.toml").write_text(
        '[package]\nname = "app"\nversion = "0.1.0"\nkind = "application"\n'
        '[dependencies]\nstd = "builtin"\nservice = { path = "../service" }\n'
        'util = { path = "../util" }\n'
    )
    (app_dir / "Zeno.lock").write_text(
        'version = 1\nroot = "app"\ncompiler = "zeno 0.3.0"\n\n'
        '[[package]]\nname = "app"\nversion = "0.1.0"\nsource = "path:."\ntrust = []\n'
        'dependencies = [\n  { key = "service", package = "service" },\n  { key = "util", package = "util" },\n]\n\n'
        '[[package]]\nname = "service"\nversion = "0.1.0"\nsource = "path:../service"\ntrust = []\n'
        'dependencies = [\n  { key = "util", package = "util" },\n]\n\n'
        '[[package]]\nname = "util"\nversion = "0.1.0"\nsource = "path:../util"\ntrust = []\n'
        'dependencies = []\n'
    )
    util_zn = util_dir / "src" / "lib.zn"
    svc_zn = svc_dir / "src" / "lib.zn"
    app_zn = app_dir / "src" / "main.zn"

    util_zn.write_text(
        "pub struct Metric { pub base: I32 }\n"
        "fun secretBias() -> I32 { return 10 }\n"
        "@NoPanic\n"
        "pub fun score(m: Metric) -> I32 { return m.base +% secretBias() }\n"
        "pub fun wrapPair<T>(x: T) -> (T, I32) { return (move x, 1) }\n"
    )
    svc_zn.write_text(
        "use util.lib.{Metric, score}\n"
        "@NoPanic\n"
        "pub fun compute(v: I32) -> I32 { return score(Metric { base: v }) +% 2 }\n"
    )
    app_zn.write_text(
        "use std.io\n"
        "use service.lib.compute\n"
        "use util.lib.wrapPair\n"
        "@NoPanic\n"
        "fun runSafe(v: I32) -> I32 { return compute(v) }\n"
        "pub fun main() {\n"
        "    let a = runSafe(30)\n"
        "    let p = wrapPair::<I32>(a)\n"
        "    let out = p.0 +% p.1\n"
        '    io.println("{out}")\n'
        "}\n"
    )
    sj = root / "dep_chain.stats.json"
    out_bin = root / "appBin"

    # 1. Cold build: compiles core, alloc, std, util, service (5 upstream packages) + app.
    run([zeno, "build", app_dir, "--cache-dir", cache, "-o", out_bin], stats_json=sj)
    s1 = json.loads(sj.read_text())
    total_pkg_objs = s1["package_objects_compiled"]
    assert s1["packages_compiled"] == 6 and total_pkg_objs >= 5, s1
    assert run([out_bin]).stdout == "43\n"

    # 2. Private impl edit in util (secretBias 10 -> 50): ONLY util recompiles!
    #    core/alloc/std/service ALL hit cache; app has 0 checked, 0 objects compiled (pure relink)!
    util_zn.write_text(
        "pub struct Metric { pub base: I32 }\n"
        "fun secretBias() -> I32 { return 50 }\n"
        "@NoPanic\n"
        "pub fun score(m: Metric) -> I32 { return m.base +% secretBias() }\n"
        "pub fun wrapPair<T>(x: T) -> (T, I32) { return (move x, 1) }\n"
    )
    run([zeno, "build", app_dir, "--cache-dir", cache, "-o", out_bin], stats_json=sj)
    s2 = json.loads(sj.read_text())
    assert s2["packages_compiled"] == 1 and s2["packages_reused"] == 5, s2
    assert s2["package_objects_compiled"] == 1 and s2["package_objects_reused"] == total_pkg_objs - 1, s2
    assert s2["functions_checked"] == 0, s2
    assert s2["objects_compiled"] == 0 and s2["objects_reused"] == 1, s2
    assert run([out_bin]).stdout == "83\n"

    # 3. Generic template body change in util (wrapPair tag 1 -> 7): invalidates interfaceFingerprint!
    util_zn.write_text(
        "pub struct Metric { pub base: I32 }\n"
        "fun secretBias() -> I32 { return 50 }\n"
        "@NoPanic\n"
        "pub fun score(m: Metric) -> I32 { return m.base +% secretBias() }\n"
        "pub fun wrapPair<T>(x: T) -> (T, I32) { return (move x, 7) }\n"
    )
    run([zeno, "build", app_dir, "--cache-dir", cache, "-o", out_bin], stats_json=sj)
    assert run([out_bin]).stdout == "89\n"

    # 4. Layout change in util (add field `bonus: I32` to Metric): propagates cleanly to service & app!
    util_zn.write_text(
        "pub struct Metric { pub base: I32\n pub bonus: I32 }\n"
        "fun secretBias() -> I32 { return 50 }\n"
        "@NoPanic\n"
        "pub fun score(m: Metric) -> I32 { return m.base +% m.bonus +% secretBias() }\n"
        "pub fun wrapPair<T>(x: T) -> (T, I32) { return (move x, 7) }\n"
    )
    svc_zn.write_text(
        "use util.lib.{Metric, score}\n"
        "@NoPanic\n"
        "pub fun compute(v: I32) -> I32 { return score(Metric { base: v, bonus: 11 }) +% 2 }\n"
    )
    run([zeno, "build", app_dir, "--cache-dir", cache, "-o", out_bin], stats_json=sj)
    assert run([out_bin]).stdout == "100\n"

    # 5. Inferred effect propagation across packages: removing @NoPanic & introducing division
    #    in util bubbles through service into app's @NoPanic runSafe -> must fail with E0306!
    util_zn.write_text(
        "pub struct Metric { pub base: I32\n pub bonus: I32 }\n"
        "pub fun score(m: Metric) -> I32 { return (m.base + m.bonus) / 1 }\n"
        "pub fun wrapPair<T>(x: T) -> (T, I32) { return (move x, 7) }\n"
    )
    svc_zn.write_text(
        "use util.lib.{Metric, score}\n"
        "pub fun compute(v: I32) -> I32 { return score(Metric { base: v, bonus: 11 }) +% 2 }\n"
    )
    eff_fail = run([zeno, "build", app_dir, "--cache-dir", cache, "--json", "-o", out_bin], 1)
    diags = [json.loads(line) for line in eff_fail.stdout.splitlines() if line.strip()]
    assert any(d.get("code") == "E0306" for d in diags), eff_fail


def separate_package_sibling_generic_dedup_and_vtable(zeno, root):
    # Diamond DAG: app -> {pkgA, pkgB} -> shared.
    # - pkgA and pkgB both independently instantiate Vec<I32>, Option<I64>, and shared.id<I32>
    #   (tests weak_odr hidden link-time deduplication with 0 duplicate symbol errors).
    # - shared defines `pub struct Badge` + `impl Describer for Badge` without using `dyn Describer`
    #   inside shared, while app coerces `Badge` to `dyn Describer` (tests cross-package vtables).
    # - app instantiates generic from pkgA with an app-local struct (on-demand template loading).
    cache = root / "diamondCache"
    shared_dir = root / "shared"
    pkga_dir = root / "pkgA"
    pkgb_dir = root / "pkgB"
    app_dir = root / "diamondApp"
    for d in (shared_dir, pkga_dir, pkgb_dir, app_dir):
        (d / "src").mkdir(parents=True)

    (shared_dir / "Zeno.toml").write_text(
        '[package]\nname = "shared"\nversion = "0.1.0"\nkind = "library"\n'
        '[dependencies]\nstd = "builtin"\n'
    )
    (pkga_dir / "Zeno.toml").write_text(
        '[package]\nname = "pkgA"\nversion = "0.1.0"\nkind = "library"\n'
        '[dependencies]\nstd = "builtin"\nshared = { path = "../shared" }\n'
    )
    (pkgb_dir / "Zeno.toml").write_text(
        '[package]\nname = "pkgB"\nversion = "0.1.0"\nkind = "library"\n'
        '[dependencies]\nstd = "builtin"\nshared = { path = "../shared" }\n'
    )
    (app_dir / "Zeno.toml").write_text(
        '[package]\nname = "diamondApp"\nversion = "0.1.0"\nkind = "application"\n'
        '[dependencies]\nstd = "builtin"\n'
        'pkgA = { path = "../pkgA" }\n'
        'pkgB = { path = "../pkgB" }\n'
        'shared = { path = "../shared" }\n'
    )
    (app_dir / "Zeno.lock").write_text(
        'version = 1\nroot = "diamondApp"\ncompiler = "zeno 0.3.0"\n\n'
        '[[package]]\nname = "diamondApp"\nversion = "0.1.0"\nsource = "path:."\ntrust = []\n'
        'dependencies = [\n'
        '  { key = "pkgA", package = "pkgA" },\n'
        '  { key = "pkgB", package = "pkgB" },\n'
        '  { key = "shared", package = "shared" },\n'
        ']\n\n'
        '[[package]]\nname = "pkgA"\nversion = "0.1.0"\nsource = "path:../pkgA"\ntrust = []\n'
        'dependencies = [\n  { key = "shared", package = "shared" },\n]\n\n'
        '[[package]]\nname = "pkgB"\nversion = "0.1.0"\nsource = "path:../pkgB"\ntrust = []\n'
        'dependencies = [\n  { key = "shared", package = "shared" },\n]\n\n'
        '[[package]]\nname = "shared"\nversion = "0.1.0"\nsource = "path:../shared"\ntrust = []\n'
        'dependencies = []\n'
    )
    (shared_dir / "src" / "lib.zn").write_text(
        "pub interface Describer {\n"
        "    fun rank(mut self) -> I32\n"
        "}\n"
        "pub struct Badge { pub level: I32 }\n"
        "impl Describer for Badge {\n"
        "    pub fun rank(mut self) -> I32 { return self.level *% 10 }\n"
        "}\n"
        "pub fun identity<T>(x: T) -> T { return move x }\n"
    )
    (pkga_dir / "src" / "lib.zn").write_text(
        "use shared.lib.identity\n"
        "pub fun sumA() -> I32 {\n"
        "    var xs = Vec::<I32>.withCapacity(2)\n"
        "    xs.push(identity::<I32>(3))\n"
        "    xs.push(identity::<I32>(4))\n"
        "    let opt: Option<I64> = Some(10)\n"
        "    return xs.at(0) +% xs.at(1) +% I32.truncate(opt.unwrapOr(0))\n"
        "}\n"
        "pub fun boxAndUnbox<T>(move x: T, move fallback: T) -> T {\n"
        "    var v = Vec::<T>.withCapacity(1)\n"
        "    v.push(move x)\n"
        "    match v.pop() {\n"
        "        Some(item) => return move item\n"
        "        None => return move fallback\n"
        "    }\n"
        "}\n"
    )
    (pkgb_dir / "src" / "lib.zn").write_text(
        "use shared.lib.identity\n"
        "pub fun sumB() -> I32 {\n"
        "    var xs = Vec::<I32>.withCapacity(2)\n"
        "    xs.push(identity::<I32>(5))\n"
        "    xs.push(identity::<I32>(6))\n"
        "    let opt: Option<I64> = Some(20)\n"
        "    return xs.at(0) +% xs.at(1) +% I32.truncate(opt.unwrapOr(0))\n"
        "}\n"
    )
    (app_dir / "src" / "main.zn").write_text(
        "use std.io\n"
        "use pkgA.lib.{boxAndUnbox, sumA}\n"
        "use pkgB.lib.sumB\n"
        "use shared.lib.{Badge, Describer}\n"
        "struct AppItem { val: I32 }\n"
        "fun readRank(mut d: dyn Describer) -> I32 { return d.rank() }\n"
        "pub fun main() {\n"
        "    let item = boxAndUnbox::<AppItem>(AppItem { val: 7 }, AppItem { val: 0 })\n"
        "    var badge = Badge { level: 2 }\n"
        "    let total = sumA() +% sumB() +% readRank(mut badge) +% item.val\n"
        '    io.println("{total}")\n'
        "}\n"
    )
    out_bin = root / "diamondBin"
    sj = root / "diamond.stats.json"
    run([zeno, "build", app_dir, "--cache-dir", cache, "-o", out_bin], stats_json=sj)
    st = json.loads(sj.read_text())
    assert st["packages_compiled"] == 7 and st["package_objects_compiled"] >= 6, st
    # 17 + 31 + 20 + 7 = 75
    assert run([out_bin]).stdout == "75\n"


def separate_package_artifact_corruption_fallback(zeno, root):
    # Corrupting 1 `.zpa` PackageArtifact blob or 1 upstream `.zobj` blob must recover locally
    # by rebuilding ONLY that package while keeping all other upstream packages and root units cached.
    cache = root / "corruptPkgCache"
    dep_dir = root / "leafLib"
    app_dir = root / "leafApp"
    for d in (dep_dir, app_dir):
        (d / "src").mkdir(parents=True)
    (dep_dir / "Zeno.toml").write_text(
        '[package]\nname = "leafLib"\nversion = "0.1.0"\nkind = "library"\n'
        '[dependencies]\nstd = "builtin"\n'
    )
    (app_dir / "Zeno.toml").write_text(
        '[package]\nname = "leafApp"\nversion = "0.1.0"\nkind = "application"\n'
        '[dependencies]\nstd = "builtin"\nleafLib = { path = "../leafLib" }\n'
    )
    (app_dir / "Zeno.lock").write_text(
        'version = 1\nroot = "leafApp"\ncompiler = "zeno 0.3.0"\n\n'
        '[[package]]\nname = "leafApp"\nversion = "0.1.0"\nsource = "path:."\ntrust = []\n'
        'dependencies = [\n  { key = "leafLib", package = "leafLib" },\n]\n\n'
        '[[package]]\nname = "leafLib"\nversion = "0.1.0"\nsource = "path:../leafLib"\ntrust = []\n'
        'dependencies = []\n'
    )
    (dep_dir / "src" / "lib.zn").write_text("pub fun magic() -> I32 { return 777 }\n")
    (app_dir / "src" / "main.zn").write_text(
        'use std.io\nuse leafLib.lib.magic\npub fun main() { let v = magic()\n io.println("{v}") }\n'
    )
    out_bin = root / "leafBin"
    sj = root / "corrupt_pkg.stats.json"

    run([zeno, "build", app_dir, "--cache-dir", cache, "-o", out_bin], stats_json=sj)
    s0 = json.loads(sj.read_text())
    total_pkg_objs = s0["package_objects_compiled"]
    assert s0["packages_compiled"] == 5 and total_pkg_objs >= 4, s0
    assert run([out_bin]).stdout == "777\n"

    # 1. Corrupt 1 `.zpa` blob + remove build snapshot so package-artifacts are probed.
    zpas = sorted((cache / "build" / "deps").rglob("*.zpa"))
    assert len(zpas) >= 4, zpas
    zpas[0].write_bytes(b"corrupted package artifact blob")
    for snap in (cache / "build" / "snapshots").glob("b_*.zsnap"):
        snap.unlink()
    out_bin.unlink()
    run([zeno, "build", app_dir, "--cache-dir", cache, "-o", out_bin], stats_json=sj)
    s_zpa = json.loads(sj.read_text())
    assert s_zpa["packages_compiled"] == 1 and s_zpa["packages_reused"] == 4, s_zpa
    assert s_zpa["objects_compiled"] == 0 and s_zpa["objects_reused"] == 1, s_zpa
    assert run([out_bin]).stdout == "777\n"

    # 2. Corrupt 1 upstream `.zobj` blob + remove output & snapshot.
    #    Even for multi-unit packages (e.g. core with 4 units), ONLY the 1 corrupted unit is recompiled!
    plans = sorted((cache / "build" / "links").glob("*.zlnk"))
    assert plans
    entries = [line.strip() for line in plans[0].read_text().splitlines()[2:] if line.strip()]
    arg_entries = [e for e in entries if e.startswith("@arg\t")]
    obj_entries = [e for e in entries if not e.startswith("@arg\t")]
    if arg_entries:
        assert any("libzeno_pkg_leafLib_" in e for e in arg_entries), arg_entries
        assert len(obj_entries) == 1, obj_entries
    else:
        assert len(obj_entries) == total_pkg_objs + 1, (len(obj_entries), total_pkg_objs, obj_entries)
    upstream_zobjs = sorted((cache / "build" / "deps").rglob("*.zobj"))
    assert len(upstream_zobjs) == total_pkg_objs, (len(upstream_zobjs), total_pkg_objs)
    upstream_zobjs[0].write_bytes(b"bad obj")
    for snap in (cache / "build" / "snapshots").glob("b_*.zsnap"):
        snap.unlink()
    out_bin.unlink()
    run([zeno, "build", app_dir, "--cache-dir", cache, "-o", out_bin], stats_json=sj)
    s_obj = json.loads(sj.read_text())
    assert s_obj["packages_compiled"] == 1 and s_obj["packages_reused"] == 4, s_obj
    assert s_obj["package_objects_compiled"] == 1 and s_obj["package_objects_reused"] == total_pkg_objs - 1, s_obj
    assert s_obj["objects_compiled"] == 0 and s_obj["objects_reused"] == 1, s_obj
    assert run([out_bin]).stdout == "777\n"


def dual_domain_package_local_build_and_global_query_cache(zeno, root):
    # Verify default mode (NO --cache-dir and NO ZENO_CACHE_DIR):
    #   1. `zeno check` writes strictly to global $HOME/.zeno/cache/v1 and NEVER creates
    #      any `<pkg>/build/` or `<app>/.zeno-cache/` directory.
    #   2. `zeno build` places:
    #        - cross-project builtin stdlib (`core`, `alloc`, `std`) in `$HOME/.zeno/cache/v1/packages/<pkg>/`
    #          (NEVER polluting `lib/zeno/*/build/`),
    #        - shared Debug dylibs in `$HOME/.zeno/cache/v1/dylib/`,
    #        - in-project local path dep in `<dep>/build/`,
    #        - root app cache AND default output binary in `<app>/build/` (`<app>/build/debug/<app>`).
    #   3. Deleting query subdirs of `$HOME/.zeno/cache/v1` leaves `packages/` & `<pkg>/build/` intact (pure relink works!).
    #   4. Deleting `<app>/build/` leaves `$HOME/.zeno/cache/v1` intact (`check` hits!).
    #   5. Deleting ONLY `<dep>/build/` rebuilds ONLY `<dep>` while global stdlib + app reuse cache.
    #   6. Read-only upstream dep falls back cleanly to `<app>/build/deps/<pkgName>/`.
    #   7. `zeno cache status`, `zeno stats`, and `zeno clean [--deps|--global]` work across both domains.
    ws = root / "dualWs"
    (ws / "bin").mkdir(parents=True)
    local_zeno = ws / "bin" / "zeno"
    local_zeno.symlink_to(zeno)
    rt_src = zeno.parent / "libzeno-runtime.a"
    if rt_src.is_file():
        (ws / "bin" / "libzeno-runtime.a").symlink_to(rt_src)
    rt_bc_src = zeno.parent / "libzeno-runtime.bc"
    if rt_bc_src.is_file():
        (ws / "bin" / "libzeno-runtime.bc").symlink_to(rt_bc_src)
    worker_src = zeno.parent / "zeno-llvm-worker"
    if worker_src.is_file():
        (ws / "bin" / "zeno-llvm-worker").symlink_to(worker_src)
    # Copy stdlib sources into isolated workspace so discoverBuiltinRoot finds ws/lib/zeno.
    repo_stdlib = Path(__file__).resolve().parent.parent / "lib" / "zeno"
    ws_stdlib = ws / "lib" / "zeno"
    for pkg in ("core", "runtime", "alloc", "std"):
        shutil.copytree(repo_stdlib / pkg / "src", ws_stdlib / pkg / "src")
        for meta in ("Zeno.toml", "Zeno.lock"):
            src_meta = repo_stdlib / pkg / meta
            if src_meta.is_file():
                shutil.copy2(src_meta, ws_stdlib / pkg / meta)

    fake_home = ws / "fakeHome"
    fake_home.mkdir()
    global_cache_v1 = fake_home / ".zeno" / "cache" / "v1"
    clean_env = {k: v for k, v in os.environ.items() if k != "ZENO_CACHE_DIR"}
    clean_env["HOME"] = str(fake_home)
    clean_env["ZENO_DAEMON_DIR"] = str(ws / "daemons")

    def run_default(cmd, expected=0, stats_json=None):
        e = dict(clean_env)
        if stats_json is not None:
            e["ZENO_STATS_JSON"] = str(stats_json)
        return subprocess.run(
            [str(a) for a in cmd],
            text=True,
            capture_output=True,
            env=e,
        )

    def assert_run(cmd, expected=0, stats_json=None):
        res = run_default(cmd, expected, stats_json=stats_json)
        if res.returncode != expected:
            raise AssertionError(
                f"expected {expected}, got {res.returncode}\ncmd={cmd}\nstdout={res.stdout}\nstderr={res.stderr}"
            )
        return res

    dep_dir = ws / "mathDep"
    app_dir = ws / "myApp"
    for d in (dep_dir, app_dir):
        (d / "src").mkdir(parents=True)
    (dep_dir / "Zeno.toml").write_text(
        '[package]\nname = "mathDep"\nversion = "0.1.0"\nkind = "library"\n'
        '[dependencies]\nstd = "builtin"\n'
    )
    (app_dir / "Zeno.toml").write_text(
        '[package]\nname = "myApp"\nversion = "0.1.0"\nkind = "application"\n'
        '[dependencies]\nstd = "builtin"\nmathDep = { path = "../mathDep" }\n'
    )
    (app_dir / "Zeno.lock").write_text(
        'version = 1\nroot = "myApp"\ncompiler = "zeno 0.3.0"\n\n'
        '[[package]]\nname = "myApp"\nversion = "0.1.0"\nsource = "path:."\ntrust = []\n'
        'dependencies = [\n  { key = "mathDep", package = "mathDep" },\n]\n\n'
        '[[package]]\nname = "mathDep"\nversion = "0.1.0"\nsource = "path:../mathDep"\ntrust = []\n'
        'dependencies = []\n'
    )
    (dep_dir / "src" / "calc.zn").write_text("pub fun answer() -> I32 { return 42 }\n")
    (app_dir / "src" / "main.zn").write_text(
        'use std.io\nuse mathDep.calc.answer\npub fun main() { let v = answer()\n io.println("{v}") }\n'
    )
    sj = ws / "dual.stats.json"
    default_out_bin = app_dir / "build" / "debug" / "myApp"

    # 1. Pure CLI check writes ONLY to global ~/.zeno/cache/v1 and NEVER creates any `<pkg>/build/`!
    assert_run([local_zeno, "check", app_dir], stats_json=sj)
    assert (global_cache_v1 / "query-index").is_dir()
    assert (global_cache_v1 / "stats" / "query-last.json").is_file()
    assert len(list((global_cache_v1 / "package-artifacts").rglob("*.zpa"))) >= 5
    for pkg in ("core", "runtime", "alloc", "std"):
        assert not (ws_stdlib / pkg / "build").exists(), f"check must not create {pkg}/build"
    assert not (dep_dir / "build").exists(), "check must not create dep/build"
    assert not (app_dir / "build").exists(), "check must not create app/build"
    assert not (app_dir / ".zeno-cache").exists(), "must not create project .zeno-cache"

    # 2. Build (with NO -o flag!) outputs binary under `<app>/build/debug/myApp`, places builtin
    #    stdlib in global `~/.zeno/cache/v1/packages/<pkg>/`, and keeps local `mathDep` in `mathDep/build/`!
    assert_run([local_zeno, "build", app_dir], stats_json=sj)
    sb = json.loads(sj.read_text())
    total_pkg_objs = sb["package_objects_compiled"]
    assert sb["packages_compiled"] == 4 and sb["packages_reused"] == 1 and total_pkg_objs >= 4, sb
    assert default_out_bin.is_file(), f"expected default output under build/debug/: {default_out_bin}"
    assert assert_run([default_out_bin]).stdout == "42\n"
    for pkg in ("core", "alloc", "std"):
        assert not (ws_stdlib / pkg / "build").exists(), f"cross-project {pkg} must not pollute lib/zeno/{pkg}/build"
        pkg_global = global_cache_v1 / "packages" / pkg
        assert len(list((pkg_global / "artifact" / "blk").rglob("*.zpa"))) == 1
        assert len(list((pkg_global / "objects").rglob("*.zobj"))) >= 1
        for sub in ("file-index", "module-summaries", "query-index", "query-data", "dependency-index"):
            assert (pkg_global / sub).is_dir(), f"missing global v1 packages/{pkg}/{sub}"
    assert len(list((dep_dir / "build" / "artifact" / "blk").rglob("*.zpa"))) == 1
    assert len(list((dep_dir / "build" / "objects").rglob("*.zobj"))) == 1
    for sub in ("file-index", "module-summaries", "query-index", "query-data", "dependency-index"):
        assert (dep_dir / "build" / sub).is_dir(), f"missing dep/build/{sub}"
    assert (app_dir / "build" / "stats" / "build-last.json").is_file()
    plans = list((app_dir / "build" / "links").glob("*.zlnk"))
    assert len(plans) == 1
    plan_lines = plans[0].read_text().splitlines()
    assert plan_lines[0] == "ZLN3", plan_lines
    assert any(str(dep_dir.resolve() / "build") in line for line in plan_lines[2:]), plan_lines

    # 3. `zeno cache status` & `zeno stats --scope build|query` report both domains accurately.
    st_json = json.loads(assert_run([local_zeno, "cache", "status", app_dir, "--json"]).stdout)
    assert st_json["isolated_override"] is False, st_json
    assert Path(st_json["build"]["dir"]).resolve() == (app_dir / "build").resolve(), st_json
    assert Path(st_json["query"]["dir"]).resolve() == global_cache_v1.resolve(), st_json
    up_names = {u["name"] for u in st_json["upstream_packages"]}
    assert {"core", "alloc", "std", "mathDep"}.issubset(up_names), up_names
    b_stat = json.loads(assert_run([local_zeno, "cache", "stats", app_dir, "--scope", "build", "--json"]).stdout)
    q_stat = json.loads(assert_run([local_zeno, "cache", "stats", app_dir, "--scope", "query", "--json"]).stdout)
    assert b_stat["command"] == "build" and q_stat["command"] == "check", (b_stat, q_stat)

    # 4. Delete query subdirs of ~/.zeno/cache/v1 (leaving packages/ & dylib/) + remove binary -> pure relink succeeds!
    for qsub in ("snapshots", "package-artifacts", "module-summaries", "file-index",
                 "query-index", "query-data", "dependency-index", "stats"):
        qp = global_cache_v1 / qsub
        if qp.exists():
            shutil.rmtree(qp)
    default_out_bin.unlink()
    assert_run([local_zeno, "build", app_dir], stats_json=sj)
    sr = json.loads(sj.read_text())
    assert sr["cache_hit_kind"] == "relinked", sr
    assert sr["packages_compiled"] == 0 and sr["objects_compiled"] == 0, sr
    assert assert_run([default_out_bin]).stdout == "42\n"

    # 5. Re-warm check snapshot, delete ONLY app/build -> `check` still hits global query cache!
    assert_run([local_zeno, "check", app_dir], stats_json=sj)
    shutil.rmtree(app_dir / "build")
    assert_run([local_zeno, "check", app_dir], stats_json=sj)
    sc = json.loads(sj.read_text())
    assert sc["cache_hit_kind"] == "check-hit" and sc["files_parsed"] == 0, sc

    # Rebuild app/build cleanly, then delete ONLY mathDep/build + output -> rebuilds ONLY mathDep!
    assert_run([local_zeno, "build", app_dir], stats_json=sj)
    shutil.rmtree(dep_dir / "build")
    default_out_bin.unlink()
    assert_run([local_zeno, "build", app_dir], stats_json=sj)
    sd = json.loads(sj.read_text())
    assert sd["packages_compiled"] == 1 and sd["packages_reused"] == 4, sd
    assert sd["package_objects_compiled"] == 1 and sd["package_objects_reused"] == total_pkg_objs - 1, sd
    assert sd["objects_compiled"] == 0 and sd["objects_reused"] == 1, sd
    assert (dep_dir / "build" / "objects").is_dir()

    # 6. Read-only upstream package falls back cleanly to `<app>/build/deps/<pkgName>/`.
    ro_dep = ws / "roDep"
    ro_app = ws / "roApp"
    for d in (ro_dep, ro_app):
        (d / "src").mkdir(parents=True)
    (ro_dep / "Zeno.toml").write_text(
        '[package]\nname = "roDep"\nversion = "0.1.0"\nkind = "library"\n'
        '[dependencies]\nstd = "builtin"\n'
    )
    (ro_app / "Zeno.toml").write_text(
        '[package]\nname = "roApp"\nversion = "0.1.0"\nkind = "application"\n'
        '[dependencies]\nstd = "builtin"\nroDep = { path = "../roDep" }\n'
    )
    (ro_app / "Zeno.lock").write_text(
        'version = 1\nroot = "roApp"\ncompiler = "zeno 0.3.0"\n\n'
        '[[package]]\nname = "roApp"\nversion = "0.1.0"\nsource = "path:."\ntrust = []\n'
        'dependencies = [\n  { key = "roDep", package = "roDep" },\n]\n\n'
        '[[package]]\nname = "roDep"\nversion = "0.1.0"\nsource = "path:../roDep"\ntrust = []\n'
        'dependencies = []\n'
    )
    (ro_dep / "src" / "val.zn").write_text("pub fun roVal() -> I32 { return 99 }\n")
    (ro_app / "src" / "main.zn").write_text(
        'use std.io\nuse roDep.val.roVal\npub fun main() { let v = roVal()\n io.println("{v}") }\n'
    )
    ro_bin = ro_app / "build" / "debug" / "roApp"
    os.chmod(ro_dep, 0o555)
    try:
        assert_run([local_zeno, "build", ro_app], stats_json=sj)
        s_ro1 = json.loads(sj.read_text())
        assert s_ro1["packages_compiled"] == 1 and s_ro1["packages_reused"] == 4, s_ro1
        assert not (ro_dep / "build").exists(), "read-only dep must not have build/"
        assert len(list((ro_app / "build" / "deps" / "roDep" / "objects").rglob("*.zobj"))) == 1
        assert ro_bin.is_file() and assert_run([ro_bin]).stdout == "99\n"
        # Warm build after removing binary hits fallback deps store for roDep!
        ro_bin.unlink()
        assert_run([local_zeno, "build", ro_app], stats_json=sj)
        s_ro2 = json.loads(sj.read_text())
        assert s_ro2["cache_hit_kind"] == "relinked", s_ro2
        assert assert_run([ro_bin]).stdout == "99\n"
    finally:
        os.chmod(ro_dep, 0o755)

    # 7. Canonical `cache prune` and `zeno clean` operate cleanly across local/deps/global v1 domains.
    prune_res = json.loads(
        assert_run([local_zeno, "cache", "prune", app_dir, "--scope", "build", "--max-mb", "0", "--json"]).stdout
    )
    assert prune_res["removed_files"] >= 1, prune_res

    clean_local = json.loads(assert_run([local_zeno, "clean", app_dir, "--json"]).stdout)
    assert clean_local["status"] == "ok" and not (app_dir / "build").exists(), clean_local
    assert (dep_dir / "build").exists(), "default clean must not remove dep/build"
    clean_deps = json.loads(assert_run([local_zeno, "clean", app_dir, "--deps", "--json"]).stdout)
    assert clean_deps["status"] == "ok" and not (dep_dir / "build").exists(), clean_deps
    clean_global = json.loads(assert_run([local_zeno, "clean", app_dir, "--global", "--json"]).stdout)
    assert clean_global["status"] == "ok" and not global_cache_v1.exists(), clean_global


def upstream_package_continuous_incremental_and_multi_unit(zeno, root):
    # End-to-end verification of unified per-package continuous incremental frontend/query
    # caching AND multi-unit incremental `.zobj` codegen across consecutive edits to a large
    # (>= 128 concrete functions) multi-file upstream dependency library:
    #   1. Cold build populates `<bigLib>/build/{artifact,objects,file-index,module-summaries,
    #      query-index,query-data,dependency-index}` and splits `bigLib` into 4 `.zobj` units.
    #   2. Consecutive Edit #1 (private helper in m0.zn): parses ONLY 1 file, checks ONLY 1 fn,
    #      reuses >= 140 fns, compiles ONLY 1 of bigLib's 4 `.zobj` units (reusing 3), and app
    #      pure-relinks (0 checked, 0 root objects compiled).
    #   3. Consecutive Edit #2 (private helper in m5.zn): continuously updates on top of Edit #1's
    #      incremental cache with files_parsed=1, fns_checked=1, bigLib objects=1 reused=3.
    #   4. Consecutive Edit #3 (comment-only in m11.zn): parses 1 file, checks 0 fns, compiles
    #      0 `.zobj` objects across all packages (all 4 bigLib units hit cache!).
    #   5. Consecutive `zeno check --changed` edits on bigLib reuse global query incremental shards
    #      across multiple edits with files_parsed=1, fns_checked=1, fns_reused>=140.
    ws = root / "contIncWs"
    (ws / "bin").mkdir(parents=True)
    local_zeno = ws / "bin" / "zeno"
    local_zeno.symlink_to(zeno)
    rt_src = zeno.parent / "libzeno-runtime.a"
    if rt_src.is_file():
        (ws / "bin" / "libzeno-runtime.a").symlink_to(rt_src)
    rt_bc_src = zeno.parent / "libzeno-runtime.bc"
    if rt_bc_src.is_file():
        (ws / "bin" / "libzeno-runtime.bc").symlink_to(rt_bc_src)
    repo_stdlib = Path(__file__).resolve().parent.parent / "lib" / "zeno"
    ws_stdlib = ws / "lib" / "zeno"
    for pkg in ("core", "runtime", "alloc", "std"):
        shutil.copytree(repo_stdlib / pkg / "src", ws_stdlib / pkg / "src")
        for meta in ("Zeno.toml", "Zeno.lock"):
            src_meta = repo_stdlib / pkg / meta
            if src_meta.is_file():
                shutil.copy2(src_meta, ws_stdlib / pkg / meta)

    fake_home = ws / "fakeHome"
    fake_home.mkdir()
    clean_env = {k: v for k, v in os.environ.items() if k != "ZENO_CACHE_DIR"}
    clean_env["HOME"] = str(fake_home)
    clean_env["ZENO_DAEMON_DIR"] = str(ws / "daemons")

    def assert_run(cmd, expected=0, stats_json=None):
        e = dict(clean_env)
        if stats_json is not None:
            e["ZENO_STATS_JSON"] = str(stats_json)
        res = subprocess.run(
            [str(a) for a in cmd],
            text=True,
            capture_output=True,
            env=e,
        )
        if res.returncode != expected:
            raise AssertionError(
                f"expected {expected}, got {res.returncode}\ncmd={cmd}\nstdout={res.stdout}\nstderr={res.stderr}"
            )
        return res

    lib_dir = ws / "bigLib"
    app_dir = ws / "app"
    (lib_dir / "src").mkdir(parents=True)
    (app_dir / "src").mkdir(parents=True)

    (lib_dir / "Zeno.toml").write_text(
        '[package]\nname = "bigLib"\nversion = "0.1.0"\nkind = "library"\n'
        '[dependencies]\nstd = "builtin"\n'
    )
    (app_dir / "Zeno.toml").write_text(
        '[package]\nname = "app"\nversion = "0.1.0"\nkind = "application"\n'
        '[dependencies]\nstd = "builtin"\nbigLib = { path = "../bigLib" }\n'
    )
    (app_dir / "Zeno.lock").write_text(
        'version = 1\nroot = "app"\ncompiler = "zeno 0.3.0"\n\n'
        '[[package]]\nname = "app"\nversion = "0.1.0"\nsource = "path:."\ntrust = []\n'
        'dependencies = [\n  { key = "bigLib", package = "bigLib" },\n]\n\n'
        '[[package]]\nname = "bigLib"\nversion = "0.1.0"\nsource = "path:../bigLib"\ntrust = []\n'
        'dependencies = []\n'
    )

    def render_mod(mod_idx, bias0=0):
        lines = []
        for k in range(6):
            delta = bias0 if k == 0 else (mod_idx * 10 + k)
            lines.append(f"fun priv{k}(x: I32) -> I32 {{ return x +% {delta} }}")
            lines.append(f"pub fun pub{k}(x: I32) -> I32 {{ return priv{k}(x) +% 1 }}")
        return "\n".join(lines) + "\n"

    # 12 modules * 12 fns = 144 concrete fns (+ agg.total = 145 >= 128 -> 4 codegen units!)
    for m in range(12):
        (lib_dir / "src" / f"m{m}.zn").write_text(render_mod(m, bias0=m))
    agg_uses = "\n".join(f"use bigLib.m{m}" for m in range(12))
    agg_sum = " +% ".join(f"m{m}.pub0(1)" for m in range(12))
    (lib_dir / "src" / "agg.zn").write_text(
        f"{agg_uses}\n"
        f"pub fun total() -> I32 {{ return {agg_sum} }}\n"
    )
    (app_dir / "src" / "main.zn").write_text(
        'use std.io\nuse bigLib.agg.total\n'
        'pub fun main() {\n'
        '    let v = total()\n'
        '    io.println("{v}")\n'
        '}\n'
    )
    sj = ws / "cont_inc.stats.json"
    out_bin = ws / "appBin"
    # Baseline total: sum_{m=0..11} (1 + m + 1) = 24 + 66 = 90
    base_total = sum(1 + m + 1 for m in range(12))

    # 1. Cold build
    assert_run([local_zeno, "build", app_dir, "--explain-rebuild", "-o", out_bin], stats_json=sj)
    s0 = json.loads(sj.read_text())
    assert s0["packages_compiled"] == 5 and s0["packages_reused"] == 0, s0
    big_objs = list((lib_dir / "build" / "objects").rglob("*.zobj"))
    assert len(big_objs) == 8, f"expected 8 codegen units for 145-fn bigLib, got {len(big_objs)}"
    stdlib_objs = s0["package_objects_compiled"] - 8
    assert stdlib_objs >= 3, s0
    for sub in ("file-index", "module-summaries", "query-index", "query-data", "dependency-index"):
        assert (lib_dir / "build" / sub).is_dir(), f"missing bigLib/build/{sub}"
    assert assert_run([out_bin]).stdout == f"{base_total}\n"

    # 2. Consecutive Edit #1: edit priv0 in m0.zn (+100)
    #    Module-first grouping keeps m0.zn cohesive -> only m0.zn + at most a few sibling modules
    #    sharing that unit are lazily parsed (far fewer than all 13 modules!).
    (lib_dir / "src" / "m0.zn").write_text(render_mod(0, bias0=100))
    r1 = assert_run([local_zeno, "build", app_dir, "--explain-rebuild", "-o", out_bin], stats_json=sj)
    s1 = json.loads(sj.read_text())
    assert s1["packages_compiled"] == 1 and s1["packages_reused"] == 4, s1
    assert s1["package_files_parsed"] <= 5, s1
    assert s1["package_functions_checked"] == 1, s1
    assert s1["package_functions_reused"] >= 140, s1
    assert s1["package_objects_compiled"] == 1, s1
    assert s1["package_objects_reused"] == stdlib_objs + 7, s1
    assert "zeno package bigLib built (objects=1 reused=7)" in r1.stderr, r1.stderr
    assert s1["functions_checked"] == 0 and s1["objects_compiled"] == 0 and s1["objects_reused"] >= 1, s1
    assert assert_run([out_bin]).stdout == f"{base_total + 100}\n"

    # 3. Consecutive Edit #2: edit priv0 in m5.zn (+200, building directly on Edit #1's cache!)
    (lib_dir / "src" / "m5.zn").write_text(render_mod(5, bias0=205))
    r2 = assert_run([local_zeno, "build", app_dir, "--explain-rebuild", "-o", out_bin], stats_json=sj)
    s2 = json.loads(sj.read_text())
    assert s2["packages_compiled"] == 1 and s2["packages_reused"] == 4, s2
    assert s2["package_files_parsed"] <= 5, s2
    assert s2["package_functions_checked"] == 1, s2
    assert s2["package_functions_reused"] >= 140, s2
    assert s2["package_objects_compiled"] == 1, s2
    assert s2["package_objects_reused"] == stdlib_objs + 7, s2
    assert "zeno package bigLib built (objects=1 reused=7)" in r2.stderr, r2.stderr
    assert s2["functions_checked"] == 0 and s2["objects_compiled"] == 0 and s2["objects_reused"] >= 1, s2
    assert assert_run([out_bin]).stdout == f"{base_total + 300}\n"

    # 4. Consecutive Edit #3: comment-only edit in m11.zn -> 0 functions checked, 0 objects compiled,
    #    AND 6.3 skips final link (link_time == 0, objects=0 links=0)!
    m11 = lib_dir / "src" / "m11.zn"
    m11.write_text(m11.read_text() + "// comment-only continuous incremental edit\n")
    r3 = assert_run([local_zeno, "build", app_dir, "--explain-rebuild", "-o", out_bin], stats_json=sj)
    s3 = json.loads(sj.read_text())
    assert s3["packages_compiled"] == 1 and s3["packages_reused"] == 4, s3
    assert s3["package_files_parsed"] == 1, s3
    assert s3["package_functions_checked"] == 0, s3
    assert s3["package_functions_reused"] >= 144, s3
    assert s3["package_objects_compiled"] == 0, s3
    assert s3["package_objects_reused"] == stdlib_objs + 8, s3
    assert "objects=0 links=0" in r3.stderr and s3["link_time"] == 0, (s3, r3.stderr)
    assert assert_run([out_bin]).stdout == f"{base_total + 300}\n"

    # 5. Consecutive `zeno check --changed` edits on bigLib (semantic-only mode in global query cache)
    # First edit warms bigLib's global query package store; second edit hits it incrementally!
    (lib_dir / "src" / "m3.zn").write_text(render_mod(3, bias0=33))
    assert_run([local_zeno, "check", app_dir], stats_json=sj)
    (lib_dir / "src" / "m8.zn").write_text(render_mod(8, bias0=88))
    assert_run([local_zeno, "check", app_dir], stats_json=sj)
    sc = json.loads(sj.read_text())
    assert sc["packages_compiled"] == 1 and sc["packages_reused"] == 4, sc
    assert sc["package_files_parsed"] == 1, sc
    assert sc["package_functions_checked"] == 1, sc
    assert sc["package_functions_reused"] >= 140, sc
    assert sc["package_objects_compiled"] == 0, sc


def decoupled_cgu_module_first_and_link_skip(zeno, root):
    # End-to-end verification of 6.1 (decoupled logical CGU count + module-first grouping),
    # 6.2 (unit-only LLVM IR declarations), and 6.3 (skip final link when ordered inputs & output
    # are unchanged):
    #   - 10 small modules (4 fns each = 40) + 2 normal modules (24 fns each = 48) +
    #     1 large module (96 fns, splits into 2 sub-units) + main = 185 root fns >= 128 ->
    #     16 logical CGUs even under `--jobs 4`!
    cache = root / "cgu6Cache"
    app = root / "cgu6App"
    (app / "src").mkdir(parents=True)
    (app / "Zeno.toml").write_text(
        '[package]\nname = "cgu6App"\nversion = "0.1.0"\nkind = "application"\n'
        '[dependencies]\nstd = "builtin"\n'
    )
    for s in range(10):
        lines = [f"fun sp{k}(x: I32) -> I32 {{ return x +% {s + k} }}" for k in range(3)]
        lines.append("pub fun sSum(x: I32) -> I32 { return sp0(x) +% sp1(x) +% sp2(x) }")
        (app / "src" / f"small{s}.zn").write_text("\n".join(lines) + "\n")

    def render_norm(tag, bias):
        lines = [f"fun np0(x: I32) -> I32 {{ return x +% {bias} }}"]
        for k in range(1, 23):
            lines.append(f"fun np{k}(x: I32) -> I32 {{ return x +% {k} }}")
        call_sum = " +% ".join(f"np{k}(x)" for k in range(23))
        lines.append(f"pub fun {tag}Sum(x: I32) -> I32 {{ return {call_sum} }}")
        return "\n".join(lines) + "\n"

    (app / "src" / "normA.zn").write_text(render_norm("normA", 10))
    (app / "src" / "normB.zn").write_text(render_norm("normB", 20))

    def render_giant(bias0):
        lines = [f"fun gp0(x: I32) -> I32 {{ return x +% {bias0} }}"]
        for k in range(1, 95):
            lines.append(f"fun gp{k}(x: I32) -> I32 {{ return x +% {k} }}")
        call_sum = " +% ".join(f"gp{k}(x)" for k in range(95))
        lines.append(f"pub fun giantSum(x: I32) -> I32 {{ return {call_sum} }}")
        return "\n".join(lines) + "\n"

    (app / "src" / "giant.zn").write_text(render_giant(5))
    small_uses = "\n".join(f"use cgu6App.small{s}" for s in range(10))
    small_calls = " +% ".join(f"small{s}.sSum(1)" for s in range(10))
    (app / "src" / "main.zn").write_text(
        f"use std.io\n{small_uses}\n"
        "use cgu6App.normA\nuse cgu6App.normB\nuse cgu6App.giant\n"
        "pub fun main() {\n"
        f"    let t = {small_calls} +% normA.normASum(1) +% normB.normBSum(1) +% giant.giantSum(1)\n"
        '    io.println("{t}")\n'
        "}\n"
    )
    out_bin = root / "cgu6Bin"
    sj = root / "cgu6.stats.json"
    args = [zeno, "build", app, "--jobs", "4", "--cache-dir", cache,
            "--explain-rebuild", "-o", out_bin]

    # 1. Cold build with --jobs 4 still produces 16 logical CGUs (decoupled from jobs=4!).
    r0 = run(args, stats_json=sj)
    s0 = json.loads(sj.read_text())
    assert s0["objects_compiled"] == 16 and s0["objects_reused"] == 0, (s0, r0.stderr)
    base_out = int(run([out_bin]).stdout.strip())

    # 2. Edit 1 fn in normal module normA.zn (+100): compiles 1/16 unit, module-first cohesion
    #    avoids lazily parsing unrelated modules!
    (app / "src" / "normA.zn").write_text(render_norm("normA", 110))
    r1 = run(args, stats_json=sj)
    s1 = json.loads(sj.read_text())
    assert s1["objects_compiled"] == 1 and s1["objects_reused"] == 15, (s1, r1.stderr)
    assert s1["files_parsed"] <= 5, s1
    assert int(run([out_bin]).stdout.strip()) == base_out + 100

    # 3. Edit 1 fn in large module giant.zn (+50): compiles strictly 1 of giant's 2 sub-units!
    (app / "src" / "giant.zn").write_text(render_giant(55))
    r2 = run(args, stats_json=sj)
    s2 = json.loads(sj.read_text())
    assert s2["objects_compiled"] == 1 and s2["objects_reused"] == 15, (s2, r2.stderr)
    assert int(run([out_bin]).stdout.strip()) == base_out + 150

    # 4. 6.3 Link-skip: insert uncalled dead function in normB.zn -> objects=0 links=0 reused=16!
    nb = app / "src" / "normB.zn"
    nb.write_text(nb.read_text() + "\nfun deadHelperUnused() -> I32 { return 777 }\n")
    r3 = run(args, stats_json=sj)
    s3 = json.loads(sj.read_text())
    assert "objects=0 links=0 reused=16" in r3.stderr, r3.stderr
    assert s3["objects_compiled"] == 0 and s3["objects_reused"] == 16 and s3["link_time"] == 0, s3
    assert int(run([out_bin]).stdout.strip()) == base_out + 150

    # 5. Output tampering + comment edit must NOT skip link; re-links and repairs binary.
    out_bin.write_bytes(b"tampered")
    nb.write_text(nb.read_text() + "// touch after tamper\n")
    r4 = run(args, stats_json=sj)
    assert "objects=0 links=1 reused=16" in r4.stderr, r4.stderr
    assert int(run([out_bin]).stdout.strip()) == base_out + 150


def sdk_seed_uses_workspace_sources(zeno: Path, root: Path):
    """Installed SDK seeds must not shadow workspace lib/zeno or reuse stale SDK packages."""
    triple = {
        ("Darwin", "arm64"): "aarch64-apple-darwin",
        ("Darwin", "x86_64"): "x86_64-apple-darwin",
        ("Linux", "x86_64"): "x86_64-unknown-linux-gnu",
        ("Linux", "aarch64"): "aarch64-unknown-linux-gnu",
        ("Windows", "AMD64"): "x86_64-pc-windows-gnu",
    }.get((platform.system(), platform.machine()))
    if triple is None:
        raise AssertionError(f"unsupported host for SDK seed test: {platform.system()} {platform.machine()}")
    packages = ("core", "runtime", "alloc", "std")
    workspace = root / "workspace"
    workspace_stdlib = workspace / "lib/zeno"
    sdk = workspace / "sdk"
    sdk_stdlib = sdk / "sources/stdlib"
    target = sdk / "targets" / triple
    (sdk / "bin").mkdir(parents=True)
    (sdk / "toolchain.toml").write_text("layout = 3\n")
    target.mkdir(parents=True)
    (target / "target.toml").write_text(f'triple = "{triple}"\n')
    (target / "packages").mkdir(parents=True)
    for name in packages:
        src = ROOT / "lib/zeno" / name
        for base in (workspace_stdlib, sdk_stdlib):
            dst = base / name
            dst.mkdir(parents=True)
            shutil.copytree(src / "src", dst / "src")
            for filename in ("Zeno.toml", "Zeno.api", "Zeno.lock"):
                if (src / filename).is_file():
                    shutil.copy2(src / filename, dst / filename)
        # Write a valid minimal single-file ZPKC v1 placeholder under targets/<triple>/packages/<name>.zpkg
        # to prove workspace lib/zeno still takes precedence over an installed layout-3 SDK.
        fake = target / "packages" / (name + ".zpkg")
        entries = [
            ("Zeno.toml", (sdk_stdlib / name / "Zeno.toml").read_bytes()),
            ("artifact/index", b"ZPKX\x01\x00placeholder"),
        ]
        body = bytearray()
        table = bytearray()
        data_off = 64
        for rel, blob in entries:
            rel_b = rel.encode("utf-8")
            off = data_off + len(body)
            body.extend(blob)
            table.extend(struct.pack("<I", len(rel_b)))
            table.extend(rel_b)
            table.extend(struct.pack("<QQQHH", off, len(blob), len(blob), 0, 0))
            table.extend(b"\x00" * 32)
        tbl_off = data_off + len(body)
        hdr = bytearray(64)
        hdr[0:4] = b"ZPKC"
        struct.pack_into("<HHIQQ", hdr, 4, 1, 0, len(entries), tbl_off, len(table))
        fake.write_bytes(bytes(hdr) + bytes(body) + bytes(table))
    sdk_zeno = sdk / "bin" / zeno.name
    shutil.copy2(zeno, sdk_zeno)
    env = dict(os.environ)
    env.pop("ZENO_STDLIB_FROM_SOURCE", None)
    env["ZENO_CACHE_DIR"] = str(root / "cache")
    env["ZENO_DAEMON_DIR"] = str(root / "daemons")
    runtime_ll = root / "runtime.ll"
    proc = subprocess.run(
        [sdk_zeno, "build", workspace_stdlib / "runtime", "--emit", "llvm-ir",
         "--cache-dir", root / "runtime-cache", "-o", runtime_ll],
        cwd=workspace, env=env, capture_output=True, text=True, timeout=180)
    assert proc.returncode == 0, (proc.stdout, proc.stderr)
    assert runtime_ll.is_file()
    sdk_runtime_ll = root / "sdk-runtime.ll"
    proc = subprocess.run(
        [sdk_zeno, "build", sdk_stdlib / "runtime", "--emit", "llvm-ir",
         "--cache-dir", root / "sdk-runtime-cache", "-o", sdk_runtime_ll],
        cwd=workspace, env=env, capture_output=True, text=True, timeout=180)
    assert proc.returncode == 0, (proc.stdout, proc.stderr)
    assert sdk_runtime_ll.is_file()
    app = workspace / "app"
    (app / "src").mkdir(parents=True)
    (app / "Zeno.toml").write_text(
        '[package]\nname = "app"\nkind = "application"\n[dependencies]\nstd = "builtin"\n')
    (app / "src/main.zn").write_text('use std.io\npub fun main() { io.println("ok") }\n')
    stats = root / "app-stats.json"
    env["ZENO_STATS_JSON"] = str(stats)
    proc = subprocess.run(
        [sdk_zeno, "build", app, "--emit", "llvm-ir",
         "--cache-dir", root / "app-cache", "-o", root / "app.ll"],
        cwd=workspace, env=env, capture_output=True, text=True, timeout=180)
    assert proc.returncode == 0, (proc.stdout, proc.stderr)
    data = json.loads(stats.read_text())
    assert data["packages_compiled"] >= 2, data
    assert data["package_objects_compiled"] == 0, data


def release_o3_thinlto_runtime_bitcode(zeno: Path, root: Path):
    """Verify Release -O3 + ThinLTO + runtime .bc emission/linking and native --emit obj."""
    app = root / "relApp"
    (app / "src").mkdir(parents=True)
    (app / "Zeno.toml").write_text(
        '[package]\nname = "relApp"\nversion = "0.1.0"\n'
        '[dependencies]\nstd = "builtin"\n'
        '[target]\nprofile = "hosted"\n'
    )
    (app / "src" / "main.zn").write_text(
        "use std.io.println\n"
        "fun add(a: I32, b: I32) -> I32 {\n"
        "    return a +% b\n"
        "}\n"
        "pub fun main() -> I32 {\n"
        "    let sum = add(19, 23)\n"
        "    println(\"thinlto-ok\")\n"
        "    return sum -% 42\n"
        "}\n"
    )
    # 1. --emit bc emits LLVM bitcode (raw BC\xc0\xde or Darwin bitcode wrapper \xde\xc0\x17\x0b).
    bc_path = root / "relApp.bc"
    run([zeno, "build", app, "--release", "--emit", "bc", "-o", bc_path])
    bc_hdr = bc_path.read_bytes()[:4]
    assert bc_hdr in (b"BC\xc0\xde", b"\xde\xc0\x17\x0b"), f"unexpected bitcode header: {bc_hdr!r}"

    # 2. --emit obj in --release still emits a native object (never ThinLTO bitcode).
    obj_path = root / "relApp.o"
    run([zeno, "build", app, "--release", "--emit", "obj", "-o", obj_path])
    obj_hdr = obj_path.read_bytes()[:4]
    assert obj_hdr not in (b"BC\xc0\xde", b"\xde\xc0\x17\x0b"), f"--emit obj must be native, got {obj_hdr!r}"

    # 3. Release binary links cleanly (using sibling libzeno-runtime.bc on all hosts) and runs.
    out_bin = root / "relApp.bin"
    run([zeno, "build", app, "--release", "-o", out_bin])
    res = run([out_bin])
    assert res.stdout.strip() == "thinlto-ok", res.stdout

    # 4. Repeated identical Release build hits early snapshot with 0 objects and 0 links.
    r2 = run([zeno, "build", app, "--release", "-o", out_bin, "--explain-rebuild", "--timings"])
    assert "rechecked=0 objects=0 links=0" in r2.stderr and "cache=build-hit" in r2.stderr, r2.stderr

    # 5. Strict Release ThinLTO contract: missing libzeno-runtime.bc MUST fail (no silent fallback to .a).
    a_only = root / "rt_a_only"
    a_only.mkdir()
    rt_dir_env = os.environ.get("ZENO_RUNTIME_DIR")
    rt_a_candidates = []
    if rt_dir_env:
        rt_a_candidates.append(Path(rt_dir_env) / "libzeno-runtime.a")
    rt_a_candidates.extend([zeno.parent / "libzeno-runtime.a", ROOT / "out/bootstrap/libzeno-runtime.a"])
    rt_a = next(p for p in rt_a_candidates if p.is_file())
    shutil.copy2(rt_a, a_only / "libzeno-runtime.a")
    env_a_only = os.environ.copy()
    env_a_only["ZENO_RUNTIME_DIR"] = str(a_only)
    r_missing = run(
        [zeno, "build", app, "--release", "-o", root / "relApp.missing.bin"],
        expected=1,
        env=env_a_only,
    )
    assert "missing release runtime bitcode 'libzeno-runtime.bc'" in r_missing.stderr, r_missing.stderr


def s0_cache_boundary_and_continuous_edit_recovery(zeno, root):
    """S0: Verify continuous edits, cache-root switch, and shard corruption never leak `file-index/` to CWD."""
    work_cwd = root / "isolated_cwd"
    work_cwd.mkdir(parents=True)
    pkg = root / "s0_pkg"
    (pkg / "src").mkdir(parents=True)
    (pkg / "Zeno.toml").write_text(
        '[package]\nname = "s0pkg"\nkind = "library"\n\n[dependencies]\ncore = "builtin"\n'
    )
    main_zn = pkg / "src" / "main.zn"
    main_zn.write_text('pub fun banner() -> Text { return "hello-01" }\n')
    cache_a = (root / "cache_a").resolve()
    cache_b = (root / "cache_b").resolve()
    env = dict(os.environ)
    env["ZENO_DAEMON_DIR"] = str((root / "s0_daemons").resolve())

    def check_in_cwd(cache_dir: Path):
        proc = subprocess.run(
            [str(zeno), "check", str(pkg), "--cache-dir", str(cache_dir)],
            cwd=str(work_cwd),
            env=env,
            capture_output=True,
            text=True,
            timeout=120,
        )
        assert proc.returncode == 0, (proc.returncode, proc.stdout, proc.stderr)
        assert not (work_cwd / "file-index").exists(), "leaked file-index/ into CWD"
        assert not (work_cwd / "module-summaries").exists(), "leaked module-summaries/ into CWD"

    check_in_cwd(cache_a)
    # Consecutive same-size edit with preserved mtime
    st = main_zn.stat()
    main_zn.write_text('pub fun banner() -> Text { return "hello-02" }\n')
    os.utime(main_zn, ns=(st.st_atime_ns, st.st_mtime_ns))
    check_in_cwd(cache_a)
    main_zn.write_text('pub fun banner() -> Text { return "hello-03" }\n')
    check_in_cwd(cache_a)
    # Switch cache root and corrupt a `.zfs` shard in cache_a
    check_in_cwd(cache_b)
    for zfs in cache_a.rglob("*.zfs"):
        zfs.write_bytes(b"corrupt")
        break
    check_in_cwd(cache_a)


def s4_incremental_scc_effect_addition_and_revocation(zeno, root):
    """S4: Verify recursive SCC effect addition AND revocation + unrelated module cutoff."""
    pkg = root / "s4_scc"
    (pkg / "src").mkdir(parents=True)
    (pkg / "Zeno.toml").write_text(
        '[package]\nname = "s4scc"\nkind = "library"\n\n[dependencies]\ncore = "builtin"\nalloc = "builtin"\n'
    )
    for i in range(16):
        (pkg / "src" / f"extra{i}.zn").write_text(
            f"pub fun helper{i}(x: I32) -> I32 {{ return x + {i} }}\n"
        )
    cycle_zn = pkg / "src" / "cycle.zn"
    caller_zn = pkg / "src" / "caller.zn"
    cache = (root / "s4_cache").resolve()

    cycle_zn.write_text(
        "use alloc.vec.Vec\n"
        "pub fun a(n: I32) -> I32 {\n"
        "    if n <= 0 { return 1 }\n"
        "    return b(n - 1)\n"
        "}\n"
        "pub fun b(n: I32) -> I32 {\n"
        "    if n <= 0 { return 2 }\n"
        "    return a(n - 1)\n"
        "}\n"
    )
    caller_zn.write_text(
        "use s4scc.cycle.a\n"
        "@NoAlloc\n"
        "pub fun entry() -> I32 { return a(3) }\n"
    )
    run([zeno, "check", pkg, "--cache-dir", cache])

    # 1. Private literal edit with unchanged direct effects -> O(dirty) zero-propagation cutoff!
    stats_lit = root / "lit.json"
    cycle_zn.write_text(cycle_zn.read_text().replace("return 2", "return 7"))
    run([zeno, "check", pkg, "--cache-dir", cache], stats_json=stats_lit)
    sl = json.loads(stats_lit.read_text())
    assert sl["effect_solver_nodes"] <= 4, sl

    # 2. Introduce Alloc inside recursive cycle `b`: `@NoAlloc` caller MUST fail!
    cycle_zn.write_text(
        "use alloc.vec.Vec\n"
        "pub fun a(n: I32) -> I32 {\n"
        "    if n <= 0 { return 1 }\n"
        "    return b(n - 1)\n"
        "}\n"
        "pub fun b(n: I32) -> I32 {\n"
        "    if n <= 0 {\n"
        "        var v = Vec::<I32>.withCapacity(4)\n"
        "        v.push(1)\n"
        "        return v.at(0)\n"
        "    }\n"
        "    return a(n - 1)\n"
        "}\n"
    )
    r_fail = run([zeno, "check", pkg, "--cache-dir", cache], expected=1)
    assert "reaches Alloc effect" in r_fail.stderr, r_fail.stderr

    # 3. Revoke Alloc from `b`: `@NoAlloc` diagnostic MUST disappear (sound cycle revocation)!
    cycle_zn.write_text(
        "use alloc.vec.Vec\n"
        "pub fun a(n: I32) -> I32 {\n"
        "    if n <= 0 { return 1 }\n"
        "    return b(n - 1)\n"
        "}\n"
        "pub fun b(n: I32) -> I32 {\n"
        "    if n <= 0 { return 9 }\n"
        "    return a(n - 1)\n"
        "}\n"
    )
    run([zeno, "check", pkg, "--cache-dir", cache])

    # 4. S9.2 published non-empty effect revocation: publish `b` WITH Alloc (without @NoAlloc
    #    on caller), confirm caller inherits Alloc in Zeno.api, then revoke Alloc from `b` and
    #    confirm Alloc disappears from both cycle and caller!
    caller_zn.write_text(
        "use s4scc.cycle.a\n"
        "pub fun entry() -> I32 { return a(3) }\n"
    )
    cycle_zn.write_text(
        "use alloc.vec.Vec\n"
        "pub fun a(n: I32) -> I32 {\n"
        "    if n <= 0 { return 1 }\n"
        "    return b(n - 1)\n"
        "}\n"
        "pub fun b(n: I32) -> I32 {\n"
        "    if n <= 0 {\n"
        "        var v = Vec::<I32>.withCapacity(4)\n"
        "        v.push(1)\n"
        "        return v.at(0)\n"
        "    }\n"
        "    return a(n - 1)\n"
        "}\n"
    )
    run([zeno, "api", pkg, "--update", "--cache-dir", cache])
    api_alloc = (pkg / "Zeno.api").read_text()
    assert "Alloc" in api_alloc, api_alloc
    cycle_zn.write_text(
        "use alloc.vec.Vec\n"
        "pub fun a(n: I32) -> I32 {\n"
        "    if n <= 0 { return 1 }\n"
        "    return b(n - 1)\n"
        "}\n"
        "pub fun b(n: I32) -> I32 {\n"
        "    if n <= 0 { return 4 }\n"
        "    return a(n - 1)\n"
        "}\n"
    )
    run([zeno, "api", pkg, "--update", "--cache-dir", cache])
    api_clean = (pkg / "Zeno.api").read_text()
    assert "Alloc" not in api_clean, api_clean


def s9_slot_shift_and_s11_cross_command_coverage(zeno: Path, root: Path):
    """S9.1 shard slot-shift reverse-edge preservation + S11 context->check unreachable error."""
    pkg = root / "s9s11"
    (pkg / "src").mkdir(parents=True)
    (pkg / "Zeno.toml").write_text(
        '[package]\nname = "s9s11"\nversion = "0.1.0"\nkind = "application"\n\n'
        '[dependencies]\ncore = "builtin"\n'
    )
    (pkg / "src/defs.zn").write_text(
        "pub fun aaaKeep() -> I32 { return 1 }\n"
        "pub fun targetFn() -> I32 { return 10 }\n"
        "pub fun zzzDrop() -> I32 { return 2 }\n"
    )
    (pkg / "src/main.zn").write_text(
        "use s9s11.defs.targetFn\n"
        "pub fun main() -> I32 { return targetFn() }\n"
        "fun unreachableHelper() -> I32 { return 5 }\n"
    )
    cache = (root / "s9s11_cache").resolve()
    run([zeno, "check", pkg, "--cache-dir", cache])

    # S9.1: Insert a new decl before `targetFn`, delete adjacent `zzzDrop` -> shifts shard slots!
    (pkg / "src/defs.zn").write_text(
        "pub fun aaaInserted() -> I32 { return 0 }\n"
        "pub fun aaaKeep() -> I32 { return 1 }\n"
        "pub fun targetFn() -> I32 { return 10 }\n"
    )
    run([zeno, "check", pkg, "--cache-dir", cache])
    # Now change `targetFn`'s signature -> reverse dep MUST still hit `main` after slot shift!
    (pkg / "src/defs.zn").write_text(
        "pub fun aaaInserted() -> I32 { return 0 }\n"
        "pub fun aaaKeep() -> I32 { return 1 }\n"
        "pub fun targetFn(x: I32) -> I32 { return x }\n"
    )
    r_sig = run([zeno, "check", pkg, "--cache-dir", cache], expected=1)
    assert "targetFn" in r_sig.stderr or "argument" in r_sig.stderr, r_sig.stderr

    # Restore valid signature, then introduce an error in unreachableHelper and run `context` -> `check`!
    (pkg / "src/defs.zn").write_text(
        "pub fun aaaInserted() -> I32 { return 0 }\n"
        "pub fun aaaKeep() -> I32 { return 1 }\n"
        "pub fun targetFn() -> I32 { return 10 }\n"
    )
    (pkg / "src/main.zn").write_text(
        "use s9s11.defs.targetFn\n"
        "pub fun main() -> I32 { return targetFn() }\n"
        'fun unreachableHelper() -> I32 { return "bad" }\n'
    )
    # S11: `query context` on `main` (read-only) must NOT allow subsequent `check` to miss unreachable error!
    ctx_res = run([zeno, "query", "context", pkg, "--function", "s9s11.main.main", "--cache-dir", cache])
    assert "s9s11.main.main" in ctx_res.stdout, ctx_res.stdout
    r_chk = run([zeno, "check", pkg, "--cache-dir", cache], expected=1)
    assert "type" in r_chk.stderr or "mismatch" in r_chk.stderr or "E0301" in r_chk.stderr, r_chk.stderr


def main():
    default_jobs = max(1, min(8, os.cpu_count() or 1))
    parser = argparse.ArgumentParser()
    parser.add_argument("--compiler", type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=default_jobs)
    args = parser.parse_args()
    zeno = args.compiler.resolve()
    jobs = max(1, args.jobs)
    suites = [
        # Start heavier suites first so small cases fill remaining workers cleanly.
        decoupled_cgu_module_first_and_link_skip,
        upstream_package_continuous_incremental_and_multi_unit,
        dual_domain_package_local_build_and_global_query_cache,
        sdk_seed_uses_workspace_sources,
        separate_package_dep_interface_cutoff_and_propagation,
        separate_package_sibling_generic_dedup_and_vtable,
        separate_package_stdlib_cross_project_reuse,
        separate_package_artifact_corruption_fallback,
        s0_cache_boundary_and_continuous_edit_recovery,
        s4_incremental_scc_effect_addition_and_revocation,
        s9_slot_shift_and_s11_cross_command_coverage,
        release_o3_thinlto_runtime_bitcode,
        function_cache,
        check_build_bridge,
        object_cache,
        incremental_ir_matches_clean,
        sharded_cache_corruption_isolation,
        cross_project_package_summaries_and_check_snapshot,
        cache_cli_status_and_prune,
        hir_reachability_pruning,
        multi_package_direct_units,
        p3_telemetry_and_stats,
        p3_incremental_summaries_and_dep_index,
        early_build_snapshot,
        package_unit_dependencies,
        builds,
        failure_handlers,
        api_cases,
        staged_diagnostics,
        backend_cases,
        oom_strategies,
        panic_diagnostics,
        mutex_try_new_recovery,
        mutex_payload_oom,
        interpolation,
        overflowing_object_layouts,
        aligned_closure_environment,
        foreign_callback_abi,
        file_short_writes,
        console_writes,
        environment_lookup,
    ]
    (ROOT / "out").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT / "out", ignore_cleanup_errors=True) as temp:
        root = Path(temp)

        def run_suite_fn(fn):
            suite_dir = root / fn.__name__
            suite_dir.mkdir(parents=True, exist_ok=True)
            _THREAD_STATE.cache_dir = str(suite_dir / "_cache")
            try:
                fn(zeno, suite_dir)
            finally:
                _THREAD_STATE.cache_dir = None

        if jobs == 1:
            for fn in suites:
                run_suite_fn(fn)
        else:
            with ThreadPoolExecutor(max_workers=jobs) as pool:
                futures = [pool.submit(run_suite_fn, fn) for fn in suites]
                for fut in futures:
                    fut.result()
    print("PASS: public API, reachability, reuse and invalidation, panic and OOM diagnostics")


if __name__ == "__main__":
    main()
