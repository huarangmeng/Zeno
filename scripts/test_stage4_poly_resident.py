#!/usr/bin/env python3
"""Stage 4 + Resident Worker E2E verification suite.

Verifies:
1. Resident backend worker mailbox reuse (`--mailbox` for AOT builds and
   `--jit-mailbox` for `zeno test --jit`), confirming `worker.lock`
   `requestsServed` increments across repeated invocations with zero respawns.
2. Stage 4 Dev Polymorphic Generics on a generic-heavy project with 24 distinct
   struct types instantiated across `Vec<T>`, `Option<T>`, `Box<T>`, `Shared<T>`,
   and user-defined generic types/functions (`Stack<T>`, `Pair<A, B>`,
   `identity<T>`, `swapValues<T>`):
   - Verifies >= 50% reduction in emitted generic function definitions
     (Dev polymorphic default vs `--dev-mono`).
   - Verifies 4-way runtime equivalence across:
       (a) Dev default (polymorphic + worker + dylib)
       (b) Dev `--dev-mono --dev-static-link`
       (c) Dev `--backend=clang`
       (d) Release `-O2`
   - Verifies soundness negative cases:
       * Signed `I32` vs unsigned `U32` division & comparison never collide.
       * Custom `destroy` destructor drop counter matches identically across
         all 4 build modes (Copy vs Drop never collide).
       * Padded `{ U8, I64 }` vs dense `{ I64, I64 }` struct layouts never collide.
3. Multi-unit incremental stability with Stage 4 polymorphic thunks (`--jobs 4`):
   cold build + incremental single-file edit + link + run produces identical output.
"""

from __future__ import annotations

import json
import os
import re
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
ZENO = ROOT / "out" / "dev" / "zeno"
WORKER = ROOT / "out" / "dev" / "zeno-backend-worker"


def run(cmd, cwd=None, env=None, check=True):
    merged_env = os.environ.copy()
    if not merged_env.get("ZENO_LLVM_CLANG"):
        hb = Path("/opt/homebrew/opt/llvm@23/bin/clang")
        if hb.exists():
            merged_env["ZENO_LLVM_CLANG"] = str(hb)
    if env:
        merged_env.update(env)
    t0 = time.perf_counter()
    res = subprocess.run(
        cmd,
        cwd=cwd,
        env=merged_env,
        text=True,
        capture_output=True,
    )
    dt_ms = (time.perf_counter() - t0) * 1000.0
    if check and res.returncode != 0:
        raise RuntimeError(
            f"Command failed ({res.returncode}): {' '.join(map(str, cmd))}\n"
            f"--- STDOUT ---\n{res.stdout}\n--- STDERR ---\n{res.stderr}"
        )
    return res, dt_ms


def make_generic_heavy_project(root: Path):
    (root / "src").mkdir(parents=True, exist_ok=True)
    (root / "Zeno.toml").write_text(
        '[package]\nname = "polyHeavy"\nversion = "0.1.0"\nkind = "application"\n\n'
        '[dependencies]\ncore = "builtin"\nalloc = "builtin"\nstd = "builtin"\n\n'
        '[target]\nprofile = "hosted"\n',
        encoding="utf-8",
    )

    lines = [
        "use alloc.box.Box",
        "use alloc.shared.Shared",
        "use alloc.vec.Vec",
        "use core.mem.swap",
        "use std.io.println",
        "use std.sync.AtomicUsize",
        "",
        "static DROP_COUNT: AtomicUsize = AtomicUsize.new(0)",
        "",
        "// 24 distinct 16-byte Copy structs with identical { I64, I64 } layout",
    ]
    for i in range(24):
        lines.append(f"pub copy struct Rec{i} {{\n    pub a: I64\n    pub b: I64\n}}")

    lines += [
        "",
        "// Padded 16-byte struct { U8, I64 } (must NOT collide with dense { I64, I64 })",
        "pub copy struct PaddedRec {",
        "    pub tag: U8",
        "    pub val: I64",
        "}",
        "",
        "// Custom-Drop 16-byte struct { I64, I64 } (must NOT collide with Copy Rec0..23)",
        "pub struct DropRec {",
        "    pub a: I64",
        "    pub b: I64",
        "}",
        "impl DropRec {",
        "    destroy {",
        "        let _ = DROP_COUNT.fetchAdd(1)",
        "    }",
        "}",
        "",
        "// User-defined generic container & functions",
        "struct Stack<T> {",
        "    items: Vec<T>",
        "}",
        "impl<T> Stack<T> {",
        "    fun new() -> Stack<T> {",
        "        return Stack { items: Vec::<T>.withCapacity(4) }",
        "    }",
        "    fun pushItem(mut self, move v: T) {",
        "        self.items.push(move v)",
        "    }",
        "    fun popItem(mut self) -> Option<T> {",
        "        return self.items.pop()",
        "    }",
        "    fun count(self) -> USize {",
        "        return self.items.len()",
        "    }",
        "}",
        "",
        "pub struct Pair<A, B> {",
        "    pub first: A",
        "    pub second: B",
        "}",
        "impl<A, B> Pair<A, B> {",
        "    fun make(move a: A, move b: B) -> Pair<A, B> {",
        "        return Pair { first: move a, second: move b }",
        "    }",
        "    fun takeFirst(move self) -> A {",
        "        return move self.first",
        "    }",
        "}",
        "",
        "fun identity<T>(move v: T) -> T {",
        "    return move v",
        "}",
        "",
        "fun swapValues<T>(move a: T, move b: T) -> (T, T) {",
        "    var x = move a",
        "    var y = move b",
        "    swap(mut x, mut y)",
        "    return (move x, move y)",
        "}",
        "",
        "fun unwrapOpt<T>(move opt: Option<T>) -> T {",
        "    match move opt {",
        "        Some(v) => return move v",
        "        None => panic(\"empty option\")",
        "    }",
        "}",
        "",
        "fun wrapAndUnwrap<T>(move v: T) -> T {",
        "    let opt: Option<T> = Some(move v)",
        "    return unwrapOpt::<T>(move opt)",
        "}",
        "",
        "// Signed vs unsigned arithmetic checks (plus generic identity<I32> vs identity<U32>)",
        "fun divSigned(a: I32, b: I32) -> I32 {",
        "    return a / b",
        "}",
        "",
        "fun divUnsigned(a: U32, b: U32) -> U32 {",
        "    return a / b",
        "}",
        "",
        "fun checkSignedLess(a: I32, b: I32) -> Bool {",
        "    return a < b",
        "}",
        "",
        "fun checkUnsignedLess(a: U32, b: U32) -> Bool {",
        "    return a < b",
        "}",
        "",
        "fun exerciseSignedUnsigned() -> I64 {",
        "    // -10 / 2 == -5 (signed); 0xFFFFFFF6 / 2 == 2147483643 (unsigned)",
        "    let uA: U32 = 4294967286",
        "    let uTwo: U32 = 2",
        "    let uMax: U32 = 4294967295",
        "    let uOne: U32 = 1",
        "    let uIdIn: U32 = 4294967289",
        "    let sDiv = divSigned(-10, 2)",
        "    let uDiv = divUnsigned(uA, uTwo)",
        "    let sCmp = if checkSignedLess(-1, 1) { 1 } else { 0 }",
        "    let uCmp = if checkUnsignedLess(uMax, uOne) { 1 } else { 0 }",
        "    let idS = identity::<I32>(-7)",
        "    let idU = identity::<U32>(uIdIn)",
        "    var acc: I64 = (sDiv as I64) + (uDiv as I64) + (sCmp as I64) * 100 + (uCmp as I64) * 1000",
        "    acc += (idS as I64) + ((idU % 1000) as I64)",
        "    return acc",
        "}",
        "",
        "fun exerciseDropScope() {",
        "    var st = Stack::<DropRec>.new()",
        "    st.pushItem(DropRec { a: 10, b: 20 })",
        "    st.pushItem(DropRec { a: 30, b: 40 })",
        "    let popped = st.popItem()",
        "    match move popped {",
        "        Some(v) => {",
        "            let _ = identity::<DropRec>(move v)",
        "        }",
        "        None => {}",
        "    }",
        "    let bx = Box.new(DropRec { a: 50, b: 60 })",
        "    let _ = Box.intoInner(move bx)",
        "    let sh = Shared.new(DropRec { a: 70, b: 80 })",
        "    let sh2 = sh.clone()",
        "    let _ = Shared.strongCount(sh2)",
        "}",
        "",
        "fun exerciseDropSoundness() -> I64 {",
        "    let before = DROP_COUNT.load()",
        "    exerciseDropScope()",
        "    let after = DROP_COUNT.load()",
        "    return (after - before) as I64",
        "}",
        "",
        "fun exercisePaddingSoundness() -> I64 {",
        "    let t9: U8 = 9",
        "    let t7: U8 = 7",
        "    let p1 = PaddedRec { tag: t9, val: 123456789 }",
        "    let p2 = PaddedRec { tag: t7, val: 987654321 }",
        "    let (q1, q2) = swapValues::<PaddedRec>(p1, p2)",
        "    var st = Stack::<PaddedRec>.new()",
        "    st.pushItem(q1)",
        "    st.pushItem(q2)",
        "    let top = unwrapOpt::<PaddedRec>(st.popItem())",
        "    let bot = unwrapOpt::<PaddedRec>(st.popItem())",
        "    return (top.tag as I64) * 1000 + top.val + (bot.tag as I64) * 10 + bot.val",
        "}",
        "",
        "fun runAllGenerics() -> I64 {",
        "    var total: I64 = 0",
    ]

    for i in range(24):
        lines += [
            f"    var s{i} = Stack::<Rec{i}>.new()",
            f"    let rA{i} = identity::<Rec{i}>(Rec{i} {{ a: {i + 1}, b: {(i + 1) * 3} }})",
            f"    let rB{i} = wrapAndUnwrap::<Rec{i}>(Rec{i} {{ a: {i + 2}, b: {(i + 2) * 5} }})",
            f"    let (sw1_{i}, sw2_{i}) = swapValues::<Rec{i}>(rA{i}, rB{i})",
            f"    s{i}.pushItem(sw1_{i})",
            f"    s{i}.pushItem(sw2_{i})",
            f"    let bx{i} = Box.new(unwrapOpt::<Rec{i}>(s{i}.popItem()))",
            f"    let unboxed{i} = Box.intoInner(move bx{i})",
            f"    let sh{i} = Shared.new(unwrapOpt::<Rec{i}>(s{i}.popItem()))",
            f"    let p{i} = Pair::<Rec{i}, I64>.make(unboxed{i}, Shared.strongCount(sh{i}) as I64)",
            f"    let first{i} = p{i}.takeFirst()",
            f"    total += first{i}.a + first{i}.b + sh{i}.value.a + sh{i}.value.b",
        ]

    lines += [
        "    let su = exerciseSignedUnsigned()",
        "    let dr = exerciseDropSoundness()",
        "    let pd = exercisePaddingSoundness()",
        "    return total + su + dr * 100000 + pd",
        "}",
        "",
        "pub fun main() {",
        "    let result = runAllGenerics()",
        "    let drops = DROP_COUNT.load()",
        '    println("RESULT=")',
        "    var line = String.withCapacity(64)",
        '    line.push("sum=")',
        "    line.pushFormat(result)",
        '    line.push(" drops=")',
        "    line.pushFormat(drops)",
        "    println(line.view())",
        "}",
        "",
        "example stage4PolyGenericsAndSoundness {",
        "    let dr = exerciseDropSoundness()",
        "    expect dr == 4",
        "    let su = exerciseSignedUnsigned()",
        "    expect su == 2147484020",
        "    let pd = exercisePaddingSoundness()",
        "    expect pd == 1111120180",
        "    let all = runAllGenerics()",
        "    expect all != 0",
        "}",
    ]
    (root / "src" / "main.zn").write_text("\n".join(lines) + "\n", encoding="utf-8")


def count_ir_definitions(ir_text: str):
    defs = re.findall(r"^define\b[^\n]*@(\"[^\"]+\"|[A-Za-z0-9_.$]+)\(", ir_text, re.MULTILINE)
    poly_defs = [d for d in defs if "zeno.poly." in d or "zeno.gshare." in d]
    return len(defs), len(poly_defs)


def test_stage4_poly_and_equivalence(work: Path):
    print("\n=== [1/3] Stage 4 Polymorphic Generics: IR Reduction & 4-Way Equivalence ===")
    proj = work / "poly_heavy"
    make_generic_heavy_project(proj)

    # 1a. Compare emitted LLVM IR: Dev default (Stage 4 poly) vs --dev-mono
    ir_poly = work / "poly.ll"
    ir_mono = work / "mono.ll"
    res_poly, dt_poly = run(
        [str(ZENO), "build", str(proj), "--emit", "llvm-ir", "-o", str(ir_poly), "--explain-rebuild", "--cache-dir", str(work / "c_poly_ir")]
    )
    res_mono, dt_mono = run(
        [str(ZENO), "build", str(proj), "--emit", "llvm-ir", "-Z", "dev-generics=mono", "-o", str(ir_mono), "--explain-rebuild", "--cache-dir", str(work / "c_mono_ir")]
    )
    poly_total, poly_shared = count_ir_definitions(ir_poly.read_text(encoding="utf-8"))
    mono_total, mono_shared = count_ir_definitions(ir_mono.read_text(encoding="utf-8"))
    reduction = (mono_total - poly_total) / max(mono_total, 1) * 100.0
    print(f"  LLVM IR defines: --dev-mono={mono_total} -> Stage4-poly={poly_total} ({reduction:.1f}% reduction, {poly_shared} canonical shared symbols)")
    for line in res_poly.stderr.splitlines():
        if "zeno poly-generic" in line:
            print(f"  poly telemetry: {line.strip()}")
    assert poly_shared > 0, f"expected canonical zeno.poly/gshare symbols, got {poly_shared}"
    assert mono_shared == 0, f"expected --dev-mono to emit 0 shared symbols, got {mono_shared}"
    assert reduction >= 50.0, f"expected >= 50% function codegen reduction on 24-type generic workload, got {reduction:.1f}% ({mono_total} -> {poly_total})"

    # 1b. 4-way runtime equivalence
    modes = [
        ("dev_poly_worker_dylib", ["-Z", "dev-link=dylib", "-Z", "backend=worker", "--cache-dir", str(work / "c_mode_a")]),
        ("dev_mono_static", ["-Z", "dev-generics=mono", "-Z", "dev-link=static", "--cache-dir", str(work / "c_mode_b")]),
        ("dev_poly_clang", ["-Z", "backend=clang", "-Z", "dev-link=static", "--cache-dir", str(work / "c_mode_c")]),
        ("release_o2", ["--release", "-O2", "--cache-dir", str(work / "c_mode_d")]),
    ]
    outputs = {}
    for name, flags in modes:
        bin_path = work / f"bin_{name}"
        _, dt_build = run([str(ZENO), "build", str(proj), "-o", str(bin_path)] + flags)
        run_res, dt_run = run([str(bin_path)])
        outputs[name] = run_res.stdout.strip()
        print(f"  mode={name:22s} build={dt_build:6.1f}ms run={dt_run:5.1f}ms -> {outputs[name].replace(chr(10), ' | ')}")

    expected = outputs["release_o2"]
    assert "drops=4" in expected, f"expected exact drop count drops=4, got: {expected}"
    for name, out in outputs.items():
        assert out == expected, f"4-way equivalence mismatch! {name}={out!r} != release_o2={expected!r}"
    print("  PASS: 4-way equivalence & >=50% generic IR reduction verified!")


def test_resident_worker_mailbox_reuse(work: Path):
    print("\n=== [2/3] Resident Backend Worker Mailbox Reuse (AOT + MCJIT) ===")
    mbox_base = work / "resident_mbox"
    mbox_base.mkdir(parents=True, exist_ok=True)
    env = {"ZENO_DAEMON_DIR": str(mbox_base)}

    proj = work / "poly_heavy"
    bin1 = work / "res_bin1"
    bin2 = work / "res_bin2"

    # Two separate AOT builds through resident compile worker
    _, dt_b1 = run(
        [str(ZENO), "build", str(proj), "-o", str(bin1), "-Z", "backend=worker", "--jobs", "2", "--cache-dir", str(work / "c_res_1")],
        env=env,
    )
    _, dt_b2 = run(
        [str(ZENO), "build", str(proj), "-o", str(bin2), "-Z", "backend=worker", "--jobs", "2", "--cache-dir", str(work / "c_res_2")],
        env=env,
    )
    compile_locks = list(mbox_base.glob("worker_compile_*/worker.lock"))
    assert len(compile_locks) == 1, f"expected 1 compile worker lock, found {compile_locks}"
    c_lock = json.loads(compile_locks[0].read_text(encoding="utf-8"))
    print(f"  compile resident worker: pid={c_lock['pid']} requestsServed={c_lock['requestsServed']} b1={dt_b1:.1f}ms b2={dt_b2:.1f}ms")
    assert c_lock["kind"] == "compile"
    assert c_lock["requestsServed"] >= 2, f"expected resident compile worker reuse (>=2 requests), got {c_lock}"

    # Two separate `zeno test -Z test-exec=jit` runs through resident JIT worker
    _, dt_j1 = run(
        [str(ZENO), "test", str(proj), "-Z", "test-exec=jit", "--cache-dir", str(work / "c_jit_1")],
        env=env,
    )
    _, dt_j2 = run(
        [str(ZENO), "test", str(proj), "-Z", "test-exec=jit", "--cache-dir", str(work / "c_jit_2")],
        env=env,
    )
    jit_locks = list(mbox_base.glob("worker_jit_*/worker.lock"))
    assert len(jit_locks) == 1, f"expected 1 jit worker lock, found {jit_locks}"
    j_lock = json.loads(jit_locks[0].read_text(encoding="utf-8"))
    print(f"  jit resident worker:     pid={j_lock['pid']} requestsServed={j_lock['requestsServed']} j1={dt_j1:.1f}ms j2={dt_j2:.1f}ms")
    assert j_lock["kind"] == "jit"
    assert j_lock["requestsServed"] >= 2, f"expected resident jit worker reuse (>=2 requests), got {j_lock}"

    # Cleanly terminate our test-scoped resident workers so we leave zero stray processes
    for lock_data in (c_lock, j_lock):
        pid = int(lock_data.get("pid", 0))
        if pid > 1:
            try:
                os.kill(pid, signal.SIGTERM)
            except ProcessLookupError:
                pass
    print("  PASS: Resident AOT & JIT worker mailbox reuse verified!")


def test_multi_unit_incremental_poly_thunks(work: Path):
    print("\n=== [3/3] Multi-Unit Incremental Build with Stage 4 Poly Thunks (--jobs 4) ===")
    proj = work / "poly_heavy"
    cache = work / "c_multi_inc"
    bin_path = work / "multi_inc_bin"

    # Cold multi-unit build
    _, dt_cold = run(
        [str(ZENO), "build", str(proj), "-o", str(bin_path), "--jobs", "4", "-Z", "dev-link=static", "--cache-dir", str(cache)]
    )
    out1, _ = run([str(bin_path)])

    # Edit main.zn slightly (dirtying 1 unit while other generic CGUs remain cached!)
    main_file = proj / "src" / "main.zn"
    orig = main_file.read_text(encoding="utf-8")
    edited = orig.replace('println("RESULT=")', 'println("RESULT_EDITED=")')
    assert edited != orig
    main_file.write_text(edited, encoding="utf-8")

    _, dt_warm = run(
        [str(ZENO), "build", str(proj), "-o", str(bin_path), "--jobs", "4", "-Z", "dev-link=static", "--cache-dir", str(cache)]
    )
    out2, _ = run([str(bin_path)])
    print(f"  multi-unit cold={dt_cold:.1f}ms warm-edit={dt_warm:.1f}ms")
    assert out2.stdout.replace("RESULT_EDITED=", "RESULT=") == out1.stdout, (
        f"incremental multi-unit output mismatch:\n{out1.stdout}\nvs\n{out2.stdout}"
    )
    print("  PASS: Multi-unit incremental rebuild with Stage 4 poly thunks verified!")


def main():
    assert ZENO.exists(), f"missing {ZENO}"
    assert WORKER.exists(), f"missing {WORKER}"
    with tempfile.TemporaryDirectory(prefix="zeno_stage4_") as tmp:
        work = Path(tmp)
        test_stage4_poly_and_equivalence(work)
        test_resident_worker_mailbox_reuse(work)
        test_multi_unit_incremental_poly_thunks(work)
    print("\nALL STAGE 4 + RESIDENT WORKER TESTS PASSED (3/3)")


if __name__ == "__main__":
    main()
