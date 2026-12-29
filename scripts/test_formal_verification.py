#!/usr/bin/env python3
"""End-to-end integration test suite for Zeno Formal Verification (V1-V4)."""

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def run_cmd(cmd, cwd=ROOT, check=False, timeout=180):
    env = os.environ.copy()
    env.setdefault("ZENO_DAEMON_NESTED", "1")
    res = subprocess.run(
        cmd,
        cwd=str(cwd),
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        timeout=timeout,
    )
    if check and res.returncode != 0:
        raise AssertionError(
            f"Command failed (rc={res.returncode}): {' '.join(cmd)}\n"
            f"STDOUT:\n{res.stdout}\nSTDERR:\n{res.stderr}"
        )
    return res


def test_deterministic_and_json_verify(compiler: str):
    target = ROOT / "tests/spec/compile-pass/formalVerificationCore.zn"
    res = run_cmd([compiler, "verify", str(target), "--strict", "--audit-trust", "--json"], check=True)
    data = json.loads(res.stdout)
    assert data["tool"] == "zeno-verify"
    assert data["summary"]["refuted"] == 0
    assert data["summary"]["unknown"] == 0
    assert data["summary"]["proved"] >= 8, f"expected >= 8 proved obligations, got {data['counts']}"
    assert data["summary"]["trustEntries"] == 1
    assert data["trustLedger"][0]["kind"] == "trust-assume"
    print("  [ok] deterministic verify + --strict + --audit-trust + --json")


def test_binary_search_and_bitset_pilots(compiler: str):
    target = ROOT / "tests/spec/compile-pass/formalVerificationPilots.zn"
    res = run_cmd([compiler, "verify", str(target), "--strict", "--json"], check=True)
    data = json.loads(res.stdout)
    assert data["summary"]["refuted"] == 0
    assert data["summary"]["unknown"] == 0
    assert data["summary"]["proved"] >= 8
    print("  [ok] stdlib pilots (binarySearch midpoint/bounds, BitSet mask, BoundedSliceState)")


def test_smt_z3_proves_unknown_and_synthesizes_counterexample(compiler: str, tmpdir: Path):
    if shutil.which("z3") is None:
        print("  [skip] z3 not installed; skipping SMT backend tests")
        return

    # 1) Obligation that built-in linear kernel leaves Unknown (nonlinear / quadratic: x * x >= 0),
    #    which Z3 solves to Proved (`smt-z3`).
    nl_file = tmpdir / "nonlinear.zn"
    nl_file.write_text(
        "pub fun sqNonNeg(x: I64) -> I64\n"
        "    ensures result >= 0\n"
        "{\n"
        "    spec assert x * x >= 0\n"
        "    return x * x\n"
        "}\n"
    )
    det_res = run_cmd([compiler, "verify", str(nl_file), "--solver=none", "--json"], check=True)
    det_data = json.loads(det_res.stdout)
    assert det_data["summary"]["unknown"] >= 1, "nonlinear x*x >= 0 should be Unknown for linear kernel"

    ledger_path = tmpdir / "nl_ledger.json"
    z3_res = run_cmd(
        [compiler, "verify", str(nl_file), "--solver=z3", "--strict", f"--emit-ledger={ledger_path}", "--json"],
        check=True,
    )
    z3_data = json.loads(z3_res.stdout)
    assert z3_data["summary"]["refuted"] == 0
    assert z3_data["summary"]["unknown"] == 0
    assert any(ob["rule"] == "smt-z3" for ob in z3_data["obligations"])

    # 2) Offline ledger check passes without Z3!
    off_res = run_cmd(
        [compiler, "verify", str(nl_file), "--solver=none", f"--check-ledger={ledger_path}"],
        check=True,
    )
    assert "ledger check: ok" in off_res.stdout

    # 3) Mutating the function invalidates the ledger hash and fails offline check!
    nl_file.write_text(
        "pub fun sqNonNeg(x: I64) -> I64\n"
        "    ensures result >= 1\n"
        "{\n"
        "    spec assert x * x >= 1\n"
        "    return x * x\n"
        "}\n"
    )
    drift_res = run_cmd(
        [compiler, "verify", str(nl_file), "--solver=none", f"--check-ledger={ledger_path}"],
        check=False,
    )
    assert drift_res.returncode != 0, "expected drifted contract to fail --check-ledger"

    # 4) Z3 refutes `x * x >= 1` and synthesizes a concrete counterexample (`x = 0`) + replay `example`!
    ce_res = run_cmd([compiler, "verify", str(nl_file), "--solver=z3", "--json"], check=False)
    assert ce_res.returncode != 0
    ce_data = json.loads(ce_res.stdout)
    assert ce_data["summary"]["refuted"] >= 1
    refuted = [ob for ob in ce_data["obligations"] if ob["status"] == "refuted"]
    assert any(ob.get("counterexample") for ob in refuted), f"missing counterexample in {refuted}"
    assert any("example counterexample_" in ob.get("counterexampleExample", "") for ob in refuted)
    print("  [ok] V4 SMT (z3) proof promotion, offline ledger lockfile + drift check, counterexample synthesis")


def test_contract_clauses_and_fmt(compiler: str, tmpdir: Path):
    clause_file = tmpdir / "clause_contract.zn"
    clause_file.write_text(
        "pub fun clampOne(x: USize, limit: USize) -> USize\n"
        "    requires x <= limit\n"
        "    ensures result <= limit\n"
        "{\n"
        "    return x\n"
        "}\n"
    )
    run_cmd([compiler, "verify", str(clause_file), "--strict"], check=True)
    # Ensure `zeno fmt` is idempotent on post-signature clauses.
    fmt1 = run_cmd([compiler, "fmt", str(clause_file)], check=True).stdout
    fmt_file = tmpdir / "formatted_contract.zn"
    fmt_file.write_text(fmt1)
    fmt2 = run_cmd([compiler, "fmt", str(fmt_file)], check=True).stdout
    assert fmt1 == fmt2, "zeno fmt was not idempotent on post-signature contract clauses"
    print("  [ok] post-signature contract clauses & zeno fmt idempotency")


def test_preview_writes_and_trust_compatibility(compiler: str, tmpdir: Path):
    base_dir = tmpdir / "pkg_base"
    cand_dir = tmpdir / "pkg_cand"
    for d in (base_dir, cand_dir):
        (d / "src").mkdir(parents=True)
        (d / "Zeno.toml").write_text(
            '[package]\nname = "fvdemo"\nversion = "0.1.0"\nkind = "library"\n'
        )
    (base_dir / "src/lib.zn").write_text(
        "pub fun readOnly(x: USize) -> USize\n"
        "    writes ()\n"
        "    ensures result == x\n"
        "{\n"
        "    return x\n"
        "}\n"
    )
    (cand_dir / "src/lib.zn").write_text(
        "pub fun readOnly(x: USize) -> USize\n"
        "    ensures result == x\n"
        "{\n"
        "    trust assume x >= 0\n"
        "    return x\n"
        "}\n"
    )
    res = run_cmd(
        [compiler, "preview", str(cand_dir), "--against", str(base_dir), "--json"],
        check=False,
    )
    data = json.loads(res.stdout)
    findings = data.get("contractCompatibility", [])
    kinds = {f["kind"] for f in findings}
    assert "writes_expanded" in kinds, f"expected writes_expanded in {findings}"
    assert "trust_added" in kinds, f"expected trust_added in {findings}"
    assert any(f.get("blocking") for f in findings)
    print("  [ok] zeno preview detects writes_expanded and trust_added")


def test_context_and_check_audit_trust(compiler: str, tmpdir: Path):
    target = ROOT / "tests/spec/compile-pass/formalVerificationCore.zn"
    ctx_res = run_cmd(
        [compiler, "context", str(target), "--function", "boundedLoop", "--json"],
        check=True,
    )
    ctx_data = json.loads(ctx_res.stdout)
    assert "verification" in ctx_data, f"missing verification in context JSON: {list(ctx_data.keys())}"
    assert ctx_data["verification"]["proved"] >= 5
    assert ctx_data["verification"]["refuted"] == 0

    audit_res = run_cmd(
        [compiler, "check", str(target), "--audit-trust", "--cache-dir", str(tmpdir / "audit-cache")],
        check=True,
    )
    assert "Trust Ledger" in audit_res.stdout
    assert "trust-assume" in audit_res.stdout
    print("  [ok] zeno context --function --json verification summary & zeno check --audit-trust")


def test_interprocedural_ensures_instantiation(compiler: str, tmpdir: Path):
    src = tmpdir / "interproc_ensures.zn"
    src.write_text(
        "use alloc.vec.Vec\n"
        "\n"
        "fun pickValidIndex(n: USize) -> USize\n"
        "    requires n > 0\n"
        "    ensures result < n\n"
        "{\n"
        "    return n - 1\n"
        "}\n"
        "\n"
        "pub fun callerUsesCalleeEnsures(s: Slice<U64>) -> U64\n"
        "    requires s.len() > 0\n"
        "{\n"
        "    let idx = pickValidIndex(s.len())\n"
        "    return s.at(idx)\n"
        "}\n"
        "\n"
        "pub fun callerUsesPushAndIsEmpty(mut v: Vec<U64>, x: U64) -> U64 {\n"
        "    v.clear()\n"
        "    v.push(x)\n"
        "    let first = v.at(0)\n"
        "    if !v.isEmpty() {\n"
        "        return v.at(0) +% first\n"
        "    }\n"
        "    return first\n"
        "}\n"
        "\n"
        "pub fun callerUsesShortCircuitAnd(s: Slice<U64>, i: USize) -> Bool {\n"
        "    if i < s.len() && s.at(i) > 0 {\n"
        "        return true\n"
        "    }\n"
        "    return false\n"
        "}\n"
    )
    res = run_cmd([compiler, "verify", str(src), "--solver=none", "--strict", "--json"], check=True)
    data = json.loads(res.stdout)
    assert data["summary"]["refuted"] == 0, f"unexpected refutation: {data}"
    assert data["summary"]["unknown"] == 0, f"expected all interprocedural checks proved: {data}"
    assert data["summary"]["proved"] >= 5, f"expected >= 5 proved obligations, got {data['summary']}"
    print("  [ok] interprocedural ensures instantiation, isEmpty contrapositive, and && short-circuit proofs")


def test_llvm_ir_check_elimination(compiler: str, tmpdir: Path):
    src = tmpdir / "check_elim.zn"
    src.write_text(
        "use alloc.vec.Vec\n"
        "\n"
        "pub fun verifiedSafe(s: Slice<U64>, i: USize, a: U64, b: U64, d: U64) -> U64\n"
        "    requires i < s.len()\n"
        "    requires a >= b\n"
        "    requires d > 0\n"
        "{\n"
        "    let elem = s.at(i)\n"
        "    let diff = a - b\n"
        "    let quot = a / d\n"
        "    return elem +% diff +% quot\n"
        "}\n"
        "\n"
        "pub fun unverifiedGuard(s: Slice<U64>, i: USize, a: U64, b: U64, d: U64) -> U64 {\n"
        "    let elem = s.at(i)\n"
        "    let diff = a - b\n"
        "    let quot = a / d\n"
        "    return elem +% diff +% quot\n"
        "}\n"
        "\n"
        "pub fun verifiedLoopSum(data: Slice<U8>, count: USize) -> U64\n"
        "    requires count <= data.len()\n"
        "{\n"
        "    var sum: U64 = 0\n"
        "    for i in 0..count {\n"
        "        sum +%= data.at(i) as U64\n"
        "    }\n"
        "    return sum\n"
        "}\n"
        "\n"
        "pub fun main() {\n"
        "    var v = Vec::<U64>.withCapacity(2)\n"
        "    v.push(10)\n"
        "    v.push(20)\n"
        "    let s = v.view()\n"
        "    let _ = verifiedSafe(s, 0, 10, 3, 2)\n"
        "    let _ = unverifiedGuard(s, 1, 10, 3, 2)\n"
        "    var b = Vec::<U8>.withCapacity(2)\n"
        "    b.push(1)\n"
        "    b.push(2)\n"
        "    let _ = verifiedLoopSum(b.view(), 2)\n"
        "}\n"
    )
    ir_out = tmpdir / "check_elim.ll"
    run_cmd([compiler, "build", str(src), "--emit", "llvm-ir", "-o", str(ir_out)], check=True)
    ir_text = ir_out.read_text()

    def extract_fn_body(ir: str, needle: str) -> str:
        for chunk in ir.split("\ndefine "):
            first_line = chunk.split("\n", 1)[0]
            if needle in first_line:
                return chunk.split("\n}\n", 1)[0]
        raise AssertionError(f"function containing {needle!r} not found in emitted LLVM IR")

    verified_ir = extract_fn_body(ir_text, "verifiedSafe")
    unverified_ir = extract_fn_body(ir_text, "unverifiedGuard")
    loop_ir = extract_fn_body(ir_text, "verifiedLoopSum")

    # Verified function must have eliminated all 3 runtime panic guards and inlined Slice.at unchecked:
    assert "usub.with.overflow" not in verified_ir, f"expected usub overflow check elided:\n{verified_ir}"
    assert "sub nuw i64" in verified_ir, f"expected unchecked `sub nuw i64`:\n{verified_ir}"
    assert "arith.fail." not in verified_ir, f"expected division-by-zero guard elided:\n{verified_ir}"
    assert "udiv i64" in verified_ir, f"expected direct `udiv i64`:\n{verified_ir}"
    assert "panic" not in verified_ir.lower(), f"expected collection bounds panic elided:\n{verified_ir}"
    assert "Slice_at" not in verified_ir, f"expected verified Slice.at lowered inline unchecked:\n{verified_ir}"

    # Verified contract-guarded loop must eliminate both Slice.at bounds check and induction overflow check:
    assert "Slice_at" not in loop_ir, f"expected loop Slice.at lowered inline unchecked:\n{loop_ir}"
    assert "uadd.with.overflow" not in loop_ir, f"expected loop step overflow check elided:\n{loop_ir}"
    assert "add nuw i64" in loop_ir, f"expected unchecked `add nuw i64` loop step:\n{loop_ir}"
    assert "panic" not in loop_ir.lower(), f"expected loop bounds panic elided:\n{loop_ir}"

    # Unverified sibling must still retain its runtime safety checks:
    assert "usub.with.overflow" in unverified_ir, f"unverified sub must keep overflow guard:\n{unverified_ir}"
    assert "arith.fail." in unverified_ir, f"unverified div must keep zero guard:\n{unverified_ir}"
    assert "panic" in unverified_ir.lower(), f"unverified at() must keep bounds panic:\n{unverified_ir}"
    print("  [ok] proved bounds, loop step, unsigned-sub, and unsigned-div checks eliminated in LLVM IR")


def test_stdlib_and_compiler_verify(compiler: str, tmpdir: Path):
    # Gate 1: stdlib core / alloc / std must have 0 refuted obligations and meet proof floors.
    core_json_1 = ""
    for rel, min_proved in (
        ("lib/zeno/core", 720),
        ("lib/zeno/alloc", 200),
        ("lib/zeno/std", 900),
    ):
        res = run_cmd([compiler, "verify", str(ROOT / rel), "--json"], check=True)
        if rel == "lib/zeno/core":
            core_json_1 = res.stdout
        data = json.loads(res.stdout)
        summary = data["summary"]
        assert summary["refuted"] == 0, f"{rel} has refuted obligations: {summary}"
        assert summary["proved"] >= min_proved, f"{rel} proof count regressed: {summary}"

    # Gate 2: deterministic repeatability on lib/zeno/core & offline ledger check on proved pilots.
    core_json_2 = run_cmd([compiler, "verify", str(ROOT / "lib/zeno/core"), "--json"], check=True).stdout
    assert core_json_1 == core_json_2, "verify output for lib/zeno/core was not deterministic across repeat runs"
    pilots_ledger = tmpdir / "pilots_ledger.json"
    pilots_target = ROOT / "tests/spec/compile-pass/formalVerificationPilots.zn"
    run_cmd(
        [compiler, "verify", str(pilots_target), "--solver=none", "--strict", f"--emit-ledger={pilots_ledger}"],
        check=True,
    )
    chk = run_cmd(
        [compiler, "verify", str(pilots_target), "--solver=none", f"--check-ledger={pilots_ledger}"],
        check=True,
    )
    assert "ledger check: ok" in chk.stdout

    # Gate 3: full compiler package must have 0 refuted, >= 8200 proved, and ZERO trust entries!
    comp_res = run_cmd(
        [compiler, "verify", str(ROOT / "compiler"), "--audit-trust", "--json"],
        check=True,
    )
    comp_data = json.loads(comp_res.stdout)
    comp_summary = comp_data["summary"]
    assert comp_summary["refuted"] == 0, f"compiler has refuted obligations: {comp_summary}"
    assert comp_summary["proved"] >= 8200, f"compiler proof count regressed: {comp_summary}"
    non_extern_trust = [
        t for t in comp_data["trustLedger"] if t["kind"] in ("trust-block", "trust-assume")
    ]
    assert len(non_extern_trust) == 0, f"compiler/ must stay zero-trust, found: {non_extern_trust}"
    print(
        f"  [ok] stdlib & full compiler verify gates (core/alloc/std/compiler 0 refuted, "
        f"compiler {comp_summary['proved']} proved, 0 trust, deterministic ledger)"
    )


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--compiler", default=str(ROOT / "out/dev/zeno-fv"))
    args = parser.parse_args()
    compiler = args.compiler
    if not os.path.exists(compiler):
        print(f"error: compiler binary not found at {compiler}", file=sys.stderr)
        return 2

    print(f"Running formal verification integration suite with {compiler}...")
    with tempfile.TemporaryDirectory(prefix="zeno-fv-test-") as tmp:
        tmpdir = Path(tmp)
        test_deterministic_and_json_verify(compiler)
        test_binary_search_and_bitset_pilots(compiler)
        test_interprocedural_ensures_instantiation(compiler, tmpdir)
        test_llvm_ir_check_elimination(compiler, tmpdir)
        test_smt_z3_proves_unknown_and_synthesizes_counterexample(compiler, tmpdir)
        test_contract_clauses_and_fmt(compiler, tmpdir)
        test_preview_writes_and_trust_compatibility(compiler, tmpdir)
        test_context_and_check_audit_trust(compiler, tmpdir)
        test_stdlib_and_compiler_verify(compiler, tmpdir)
    print("ALL FORMAL VERIFICATION INTEGRATION TESTS PASSED!")
    return 0


if __name__ == "__main__":
    sys.exit(main())
