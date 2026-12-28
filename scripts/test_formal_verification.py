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


def run_cmd(cmd, cwd=ROOT, check=False, timeout=120):
    res = subprocess.run(
        cmd,
        cwd=str(cwd),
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


def test_fix_migrate_contracts_and_fmt(compiler: str, tmpdir: Path):
    src_file = tmpdir / "legacy_contract.zn"
    src_file.write_text(
        "@Requires(x <= limit)\n"
        "@Ensures(result <= limit)\n"
        "pub fun clampOne(x: USize, limit: USize) -> USize {\n"
        "    return x\n"
        "}\n"
    )
    out_file = tmpdir / "migrated_contract.zn"
    res = run_cmd(
        [compiler, "check", str(src_file), "--fix", "--migrate-contracts", "-o", str(out_file)],
        check=True,
    )
    migrated = out_file.read_text()
    assert "@Requires" not in migrated and "@Ensures" not in migrated
    assert "requires x<=limit" in migrated or "requires x <= limit" in migrated
    assert "ensures result<=limit" in migrated or "ensures result <= limit" in migrated
    # Ensure migrated file passes `zeno check` and `zeno verify --strict`!
    run_cmd([compiler, "verify", str(out_file), "--strict"], check=True)
    # Ensure `zeno fmt` is idempotent on post-signature clauses.
    fmt1 = run_cmd([compiler, "fmt", str(out_file)], check=True).stdout
    fmt_file = tmpdir / "formatted_contract.zn"
    fmt_file.write_text(fmt1)
    fmt2 = run_cmd([compiler, "fmt", str(fmt_file)], check=True).stdout
    assert fmt1 == fmt2, "zeno fmt was not idempotent on post-signature contract clauses"
    print("  [ok] zeno check --fix --migrate-contracts & zeno fmt idempotency")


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


def test_context_and_check_audit_trust(compiler: str):
    target = ROOT / "tests/spec/compile-pass/formalVerificationCore.zn"
    ctx_res = run_cmd(
        [compiler, "context", str(target), "--function", "boundedLoop", "--json"],
        check=True,
    )
    ctx_data = json.loads(ctx_res.stdout)
    assert "verification" in ctx_data, f"missing verification in context JSON: {list(ctx_data.keys())}"
    assert ctx_data["verification"]["proved"] >= 5
    assert ctx_data["verification"]["refuted"] == 0

    audit_res = run_cmd([compiler, "check", str(target), "--audit-trust"], check=True)
    assert "Trust Ledger" in audit_res.stdout
    assert "trust-assume" in audit_res.stdout
    print("  [ok] zeno context --function --json verification summary & zeno check --audit-trust")


def test_stdlib_and_compiler_verify(compiler: str):
    # Verify lib/zeno/core runs cleanly without crashes or refuted obligations.
    core_res = run_cmd([compiler, "verify", str(ROOT / "lib/zeno/core"), "--json"], check=True)
    core_data = json.loads(core_res.stdout)
    assert core_data["summary"]["refuted"] == 0
    # Verify compiler/src/verify self-checks cleanly with ZERO trust entries!
    comp_res = run_cmd(
        [compiler, "verify", str(ROOT / "compiler"), "--filter", "zeno.verify", "--audit-trust", "--json"],
        check=True,
    )
    comp_data = json.loads(comp_res.stdout)
    assert comp_data["summary"]["refuted"] == 0
    assert comp_data["summary"]["proved"] >= 50
    non_extern_trust = [
        t for t in comp_data["trustLedger"] if t["kind"] in ("trust-block", "trust-assume")
    ]
    assert len(non_extern_trust) == 0, f"compiler/ must stay zero-trust, found: {non_extern_trust}"
    print("  [ok] lib/zeno/core & compiler/src/verify self-verification + zero-trust audit")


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
        test_smt_z3_proves_unknown_and_synthesizes_counterexample(compiler, tmpdir)
        test_fix_migrate_contracts_and_fmt(compiler, tmpdir)
        test_preview_writes_and_trust_compatibility(compiler, tmpdir)
        test_context_and_check_audit_trust(compiler)
        test_stdlib_and_compiler_verify(compiler)
    print("ALL FORMAL VERIFICATION INTEGRATION TESTS PASSED!")
    return 0


if __name__ == "__main__":
    sys.exit(main())
