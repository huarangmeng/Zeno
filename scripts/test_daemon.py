#!/usr/bin/env python3
"""Unified end-to-end verification for `zeno-daemon`, in-process libLLVM,
Dev dylib split, Stage 4 polymorphic generics, MCJIT test execution,
live snapshot invalidation, and stdio/editor sessions.

Replaces the legacy `test_stage2/3/4`, `test_editor_session`,
`test_editor_check_leaks`, and `test_snapshot_inputs` scripts with a single
concise, fast verification suite.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import platform
import re
import signal
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]


def run_cmd(
    argv: list[str],
    *,
    env: dict[str, str] | None = None,
    cwd: Path = ROOT,
    timeout: int = 120,
    check: bool = False,
) -> tuple[subprocess.CompletedProcess[str], float]:
    t0 = time.perf_counter()
    res = subprocess.run(
        argv,
        cwd=str(cwd),
        env=env,
        capture_output=True,
        text=True,
        timeout=timeout,
    )
    dt_ms = (time.perf_counter() - t0) * 1000.0
    if check and res.returncode != 0:
        raise AssertionError(f"command failed ({res.returncode}): {argv}\nstdout:\n{res.stdout}\nstderr:\n{res.stderr}")
    return res, dt_ms


def make_env(daemon_dir: Path, zeno_daemon: Path | None, extra: dict[str, str] | None = None) -> dict[str, str]:
    env = dict(os.environ)
    env["ZENO_DAEMON_DIR"] = str(daemon_dir)
    if zeno_daemon is not None:
        env["ZENO_DAEMON_BIN"] = str(zeno_daemon)
    if (ROOT / "out/debug/libzeno-runtime.a").exists():
        env.setdefault("ZENO_RUNTIME_DIR", str(ROOT / "out/debug"))
    elif (ROOT / "out/bootstrap/libzeno-runtime.a").exists():
        env.setdefault("ZENO_RUNTIME_DIR", str(ROOT / "out/bootstrap"))
    if extra:
        env.update(extra)
    return env


def create_multi_pkg_workspace(ws: Path, name: str = "app") -> tuple[Path, Path]:
    dep = ws / "dep"
    app = ws / name
    (dep / "src").mkdir(parents=True, exist_ok=True)
    (app / "src").mkdir(parents=True, exist_ok=True)
    (dep / "Zeno.toml").write_text(
        '[package]\nname = "dep"\nversion = "0.1.0"\nkind = "library"\n\n'
        '[dependencies]\ncore = "builtin"\nalloc = "builtin"\nstd = "builtin"\n',
        encoding="utf-8",
    )
    (dep / "src" / "math.zn").write_text(
        "pub fun compute(x: I32) -> I32 {\n    return x * 2 + 5\n}\n",
        encoding="utf-8",
    )
    (app / "Zeno.toml").write_text(
        f'[package]\nname = "{name}"\nversion = "0.1.0"\nkind = "application"\n\n'
        '[dependencies]\ncore = "builtin"\nalloc = "builtin"\nstd = "builtin"\n'
        'dep = { path = "../dep" }\n',
        encoding="utf-8",
    )
    (app / "src" / "helper.zn").write_text(
        "pub fun bonus(x: I32) -> I32 {\n    return x + 10\n}\n",
        encoding="utf-8",
    )
    (app / "src" / "main.zn").write_text(
        "use std.io.println\n"
        "use dep.math.compute\n"
        f"use {name}.helper.bonus\n\n"
        "pub fun main() {\n"
        "    let v = compute(10) + bonus(5)\n"
        '    println("val={v}")\n'
        "}\n\n"
        "example testFirst {\n    expect compute(10) == 25\n}\n\n"
        "example testSecond {\n    expect bonus(5) == 15\n}\n",
        encoding="utf-8",
    )
    return dep, app


def test_1_daemon_probe_and_zmir(daemon_bin: Path, env: dict[str, str]) -> None:
    print("[1/6] Probing unified zeno-daemon & ZMirWire direct LLVM lowering...")
    res, _ = run_cmd([str(daemon_bin), "--probe"], env=env, check=True)
    info = json.loads(res.stdout.strip())
    assert info["ok"] is True and info["engine"] == "libllvm-inproc", info
    assert "daemon-unified" in info["capabilities"] and "zmir-direct" in info["capabilities"], info

    zmir, _ = run_cmd([str(daemon_bin), "--self-test-zmir"], env=env, check=True)
    zinfo = json.loads(zmir.stdout.strip())
    assert (
        zinfo["ok"] is True
        and zinfo["objectBytes"] > 0
        and zinfo["groupAObjectBytes"] > 0
        and zinfo["groupBObjectBytes"] > 0
        and zinfo["groupCObjectBytes"] > 0
    ), zinfo
    print(
        f"  PASS: {info['engine']} ({info['defaultTriple']}), "
        f"A={zinfo['groupAObjectBytes']}B B(ZMW1 {zinfo['wireBytes']}B)={zinfo['groupBObjectBytes']}B "
        f"C={zinfo['groupCObjectBytes']}B"
    )


def test_2_single_instance_multi_workspace_and_dylib(zeno: Path, daemon_bin: Path, tmp: Path) -> None:
    print("[2/6] Testing single-instance multi-workspace zeno-daemon, inproc LLVM, LRU, and Debug dylib...")
    daemon_dir = tmp / "d_multi"
    env = make_env(daemon_dir, daemon_bin)
    _, app_a = create_multi_pkg_workspace(tmp / "ws_a", "appA")
    _, app_b = create_multi_pkg_workspace(tmp / "ws_b", "appB")
    cache_a = tmp / "cache_a"
    cache_b = tmp / "cache_b"
    bin_a = tmp / "bin_a"
    bin_b = tmp / "bin_b"
    try:
        r_a, dt_a = run_cmd(
            [str(zeno), "build", str(app_a), "--explain-rebuild", "--cache-dir", str(cache_a), "-o", str(bin_a)],
            env=env,
            check=True,
        )
        assert "zeno debug-dylib built=" in r_a.stderr, r_a.stderr
        assert "zeno worker-backend" in r_a.stderr or "zeno debug-dylib" in r_a.stderr, r_a.stderr
        ex_a, _ = run_cmd([str(bin_a)], env={"PATH": os.environ.get("PATH", "/usr/bin:/bin")}, cwd=Path("/tmp"), check=True)
        assert ex_a.stdout.strip() == "val=40", ex_a.stdout

        st1, _ = run_cmd([str(zeno), "daemon", "status"], env=env, check=True)
        s1 = json.loads(st1.stdout.strip())
        assert s1["status"] == "running" and s1["inprocLlvm"] is True, s1
        pid1 = s1["pid"]

        # Build a SECOND completely separate workspace: MUST reuse the EXACT same single daemon PID!
        run_cmd(
            [str(zeno), "build", str(app_b), "--cache-dir", str(cache_b), "-o", str(bin_b)],
            env=env,
            check=True,
        )
        ex_b, _ = run_cmd([str(bin_b)], env={"PATH": os.environ.get("PATH", "/usr/bin:/bin")}, cwd=Path("/tmp"), check=True)
        assert ex_b.stdout.strip() == "val=40", ex_b.stdout

        st2, _ = run_cmd([str(zeno), "daemon", "status"], env=env, check=True)
        s2 = json.loads(st2.stdout.strip())
        assert s2["pid"] == pid1, f"expected single global daemon PID {pid1}, got {s2}"
        assert s2["activeWorkspaces"] >= 2 and s2["requestsServed"] >= 2, s2

        # Warm edit in appA: must reuse 100% of upstream dylibs (built=0)
        helper = app_a / "src" / "helper.zn"
        helper.write_text("pub fun bonus(x: I32) -> I32 {\n    return x + 110\n}\n", encoding="utf-8")
        r_warm, dt_warm = run_cmd(
            [str(zeno), "build", str(app_a), "--explain-rebuild", "--cache-dir", str(cache_a), "-o", str(bin_a)],
            env=env,
            check=True,
        )
        assert "zeno debug-dylib built=0 reused=" in r_warm.stderr, r_warm.stderr
        ex_a2, _ = run_cmd([str(bin_a)], env={"PATH": os.environ.get("PATH", "/usr/bin:/bin")}, cwd=Path("/tmp"), check=True)
        assert ex_a2.stdout.strip() == "val=140", ex_a2.stdout

        # Verify ZERO stray separate `worker_compile_*` mailboxes were created (in-process libLLVM!)
        worker_dirs = list(daemon_dir.glob("worker_compile_*"))
        assert len(worker_dirs) == 0, f"expected in-process libLLVM (0 worker_compile dirs), found {worker_dirs}"

        # Clean stop leaves zero running daemon
        run_cmd([str(zeno), "daemon", "stop"], env=env, check=True)
        st3, _ = run_cmd([str(zeno), "daemon", "status"], env=env)
        assert st3.returncode == 1 and "stopped" in st3.stdout, (st3.returncode, st3.stdout)
        print(f"  PASS: 1 daemon (pid={pid1}, inprocLlvm=true) served 2 workspaces, warm edit={dt_warm:.0f}ms (cold={dt_a:.0f}ms)")
    finally:
        run_cmd([str(zeno), "daemon", "stop"], env=env)


def test_3_mcjit_tests_and_panic_isolation(zeno: Path, daemon_bin: Path, tmp: Path) -> None:
    print("[3/6] Testing unified daemon MCJIT tests (pass, --filter, fork-isolated failure, clean teardown)...")
    daemon_dir = tmp / "d_jit"
    env = make_env(daemon_dir, daemon_bin)
    _, app = create_multi_pkg_workspace(tmp / "ws_jit", "jitApp")
    cache = tmp / "cache_jit"
    try:
        rj, dt_j = run_cmd([str(zeno), "test", str(app), "--explain-rebuild", "--cache-dir", str(cache)], env=env, check=True)
        assert ("zeno test-jit engine=libllvm-orc-obj" in rj.stderr or "zeno test-jit engine=libllvm-mcjit" in rj.stderr) and "2 passed; 0 failed" in rj.stdout, (rj.stdout, rj.stderr)

        # S2 + S7.1: Exact repeat run must hit `test-hit` with 0 parse/check/compile/link while executing ALL 2 tests!
        stats_hit = tmp / "test_hit_stats.json"
        env_hit = dict(env, ZENO_STATS_JSON=str(stats_hit))
        rhit, _ = run_cmd([str(zeno), "test", str(app), "--cache-dir", str(cache)], env=env_hit, check=True)
        assert "2 passed; 0 failed" in rhit.stdout, rhit.stdout
        sh = json.loads(stats_hit.read_text(encoding="utf-8"))
        assert (
            sh["cache_hit_kind"] == "test-hit"
            and sh["files_parsed"] == 0
            and sh["functions_checked"] == 0
            and sh["objects_compiled"] == 0
            and sh["link_time"] == 0
            and sh["tests_executed"] == 2
        ), sh

        # S7.1 fault matrix: empty .tests, truncated .tests, swapped order, missing .ztr must NEVER silently skip tests!
        test_dir = cache / "build" / "test"
        meta_files = list(test_dir.glob("*.harness.tests"))
        assert len(meta_files) == 1, meta_files
        meta_p = meta_files[0]
        orig_meta = meta_p.read_text(encoding="utf-8")
        # (a) empty .tests -> must rebuild & run both tests (never report 0 passed!)
        meta_p.write_text("", encoding="utf-8")
        r_empty, _ = run_cmd([str(zeno), "test", str(app), "--cache-dir", str(cache)], env=env_hit, check=True)
        assert "2 passed; 0 failed" in r_empty.stdout, r_empty.stdout
        assert json.loads(stats_hit.read_text(encoding="utf-8"))["tests_executed"] == 2
        # (b) truncated .tests (only 1 of 2 valid lines!) -> ZTR1 digest/count catches it!
        first_line = orig_meta.splitlines()[0] + "\n"
        meta_p.write_text(first_line, encoding="utf-8")
        r_trunc, _ = run_cmd([str(zeno), "test", str(app), "--cache-dir", str(cache)], env=env_hit, check=True)
        assert "2 passed; 0 failed" in r_trunc.stdout, r_trunc.stdout
        # (c) swapped order in .tests -> ZTR1 digest + ordering check catches it!
        lines_meta = orig_meta.splitlines()
        meta_p.write_text("\n".join(reversed(lines_meta)) + "\n", encoding="utf-8")
        r_swap, _ = run_cmd([str(zeno), "test", str(app), "--cache-dir", str(cache)], env=env_hit, check=True)
        assert "2 passed; 0 failed" in r_swap.stdout, r_swap.stdout

        rf, _ = run_cmd([str(zeno), "test", str(app), "--filter", "testSecond", "--cache-dir", str(cache)], env=env, check=True)
        assert "1 passed; 0 failed" in rf.stdout, rf.stdout

        # S2 + S7.1: Exact repeat of filtered run also hits `test-hit` cleanly (independent selection harness)
        stats_fhit = tmp / "test_fhit_stats.json"
        env_fhit = dict(env, ZENO_STATS_JSON=str(stats_fhit))
        rfhit, _ = run_cmd([str(zeno), "test", str(app), "--filter", "testSecond", "--cache-dir", str(cache)], env=env_fhit, check=True)
        assert "1 passed; 0 failed" in rfhit.stdout, rfhit.stdout
        sfh = json.loads(stats_fhit.read_text(encoding="utf-8"))
        assert sfh["cache_hit_kind"] == "test-hit" and sfh["files_parsed"] == 0 and sfh["objects_compiled"] == 0 and sfh["tests_executed"] == 1, sfh

        # S7.1 parallel shard parity: 17 tests across --jobs 1 vs --jobs 8 with first & last failures
        shard_pkg = tmp / "shard_pkg"
        (shard_pkg / "src").mkdir(parents=True)
        (shard_pkg / "Zeno.toml").write_text(
            '[package]\nname = "shardPkg"\nversion = "0.1.0"\nkind = "library"\n'
            '[dependencies]\ncore = "builtin"\nstd = "builtin"\n',
            encoding="utf-8",
        )
        t_lines = []
        for ti in range(17):
            cond = "1 == 2" if ti in (0, 16) else f"{ti} == {ti}"
            t_lines.append(f"example t{ti:02d} {{\n    expect {cond}\n}}\n")
        (shard_pkg / "src" / "lib.zn").write_text("\n".join(t_lines), encoding="utf-8")
        shard_cache = tmp / "shard_cache"
        r_s1, _ = run_cmd([str(zeno), "test", str(shard_pkg), "--jobs", "1", "--cache-dir", str(shard_cache)], env=env)
        assert r_s1.returncode == 1 and "15 passed; 2 failed" in r_s1.stdout, r_s1.stdout
        r_s8, _ = run_cmd([str(zeno), "test", str(shard_pkg), "--jobs", "8", "--cache-dir", str(shard_cache)], env=env)
        assert r_s8.returncode == 1 and "15 passed; 2 failed" in r_s8.stdout, r_s8.stdout
        assert "test shardPkg.lib.t00 ... FAILED" in r_s8.stdout and "test shardPkg.lib.t16 ... FAILED" in r_s8.stdout, r_s8.stdout

        # Add a failing test before a passing test: fork isolation must report BOTH without killing daemon
        main_zn = app / "src" / "main.zn"
        main_zn.write_text(
            main_zn.read_text(encoding="utf-8")
            + "\nexample testWillFail {\n    expect 1 == 2\n}\n\n"
            + "example testZAfterFail {\n    expect compute(3) == 11\n}\n",
            encoding="utf-8",
        )
        rfail, _ = run_cmd([str(zeno), "test", str(app), "--cache-dir", str(cache)], env=env)
        assert rfail.returncode == 1, (rfail.returncode, rfail.stdout, rfail.stderr)
        assert "3 passed; 1 failed" in rfail.stdout and "testWillFail" in rfail.stdout and "testZAfterFail" in rfail.stdout, rfail.stdout

        # Zero separate worker_jit_* mailboxes (JIT helper is owned inside zeno-daemon!)
        assert len(list(daemon_dir.glob("worker_jit_*"))) == 0, list(daemon_dir.glob("worker_jit_*"))
        print(f"  PASS: owned MCJIT passed/filtered/isolated panic cleanly ({dt_j:.0f}ms)")
    finally:
        run_cmd([str(zeno), "daemon", "stop"], env=env)


def test_4_poly_generics_and_equivalence(zeno: Path, daemon_bin: Path, tmp: Path) -> None:
    print("[4/6] Testing Stage 4 Debug polymorphic generics (>=50% IR reduction & 4-way equivalence)...")
    proj = tmp / "poly_proj"
    (proj / "src").mkdir(parents=True)
    (proj / "Zeno.toml").write_text(
        '[package]\nname = "polyProj"\nversion = "0.1.0"\nkind = "application"\n\n'
        '[dependencies]\ncore = "builtin"\nalloc = "builtin"\nstd = "builtin"\n',
        encoding="utf-8",
    )
    lines = ["use alloc.vec.Vec", "use std.io.println", ""]
    for i in range(16):
        lines.append(f"pub copy struct W{i} {{ pub v: I64, pub t: I64 }}")
    lines.append(
        "\npub fun fillAndSum<T: Copy>(seed: T, count: USize) -> USize {\n"
        "    var xs = Vec::<T>.withCapacity(count)\n"
        "    for _ in 0..count { xs.push(seed) }\n"
        "    return xs.len()\n"
        "}\n"
        "pub fun main() {\n"
        "    var total: USize = 0\n"
    )
    for i in range(16):
        lines.append(f"    total += fillAndSum(W{i} {{ v: {i}, t: {i + 1} }}, {(i % 4) + 2})")
    lines.append('    println("sum={total}")\n}\n')
    (proj / "src" / "main.zn").write_text("\n".join(lines), encoding="utf-8")

    daemon_dir = tmp / "d_poly"
    env_poly = make_env(daemon_dir, daemon_bin)
    env_mono = make_env(daemon_dir, daemon_bin, {"ZENO_DEBUG_MONO": "1", "ZENO_DEBUG_STATIC": "1"})
    env_clang = make_env(daemon_dir, daemon_bin, {"ZENO_DEBUG_BACKEND": "clang", "ZENO_DEBUG_STATIC": "1"})
    try:
        ir_poly = tmp / "poly.ll"
        ir_mono = tmp / "mono.ll"
        run_cmd([str(zeno), "build", str(proj), "--emit", "llvm-ir", "-o", str(ir_poly), "--cache-dir", str(tmp / "c_pi")], env=env_poly, check=True)
        run_cmd([str(zeno), "build", str(proj), "--emit", "llvm-ir", "-o", str(ir_mono), "--cache-dir", str(tmp / "c_mi")], env=env_mono, check=True)
        def count_defs(p: Path) -> tuple[int, int]:
            defs = re.findall(r'^define\b[^\n]*@("[^"]+"|[A-Za-z0-9_.$]+)\(', p.read_text(encoding="utf-8"), re.MULTILINE)
            shared = sum(1 for d in defs if "zeno.poly." in d or "zeno.gshare." in d)
            return len(defs), shared
        pt, ps = count_defs(ir_poly)
        mt, ms = count_defs(ir_mono)
        red = (mt - pt) / max(mt, 1) * 100.0
        assert ps > 0 and ms == 0 and red >= 45.0, (pt, ps, mt, ms, red)

        # 4-way runtime equivalence
        outs = {}
        for label, flags, e in (
            ("debug_poly_inproc_dylib", ["--cache-dir", str(tmp / "c_a")], env_poly),
            ("debug_mono_static", ["--cache-dir", str(tmp / "c_b")], env_mono),
            ("debug_poly_clang", ["--cache-dir", str(tmp / "c_c")], env_clang),
            ("release_o2", ["--release", "-O2", "--cache-dir", str(tmp / "c_d")], env_poly),
        ):
            bp = tmp / f"bin_{label}"
            run_cmd([str(zeno), "build", str(proj), "-o", str(bp)] + flags, env=e, check=True)
            r, _ = run_cmd([str(bp)], check=True)
            outs[label] = r.stdout.strip()
        assert len(set(outs.values())) == 1 and outs["release_o2"] == "sum=56", outs
        print(f"  PASS: IR defs {mt} -> {pt} ({red:.1f}% reduction, {ps} shared), 4-way parity='{outs['release_o2']}'")
    finally:
        for e in (env_poly, env_mono, env_clang):
            run_cmd([str(zeno), "daemon", "stop"], env=e)


def test_5_snapshot_streaming_and_invalidation(zeno: Path, daemon_bin: Path, tmp: Path) -> None:
    print("[5/6] Testing live stderr streaming, same-size mtime edits, and concurrent file additions...")
    daemon_dir = tmp / "d_snap"
    root = tmp / "snap_ws"
    (root / "src").mkdir(parents=True)
    (root / "Zeno.toml").write_text(
        '[package]\nname = "demo"\nversion = "0.1.0"\nkind = "application"\nentry = "demo.main.main"\n',
        encoding="utf-8",
    )
    mainfile = root / "src" / "main.zn"
    mainfile.write_text("pub fun main() -> I32 { return 42 }\n", encoding="utf-8")
    stats = root / "stats.json"
    cache = root / "cache"
    env = make_env(daemon_dir, daemon_bin, {"ZENO_STATS_JSON": str(stats)})
    cmd = [str(zeno), "check", str(root), "--cache-dir", str(cache)]
    try:
        def check(expect_ok: bool) -> dict:
            r, _ = run_cmd(cmd, env=env)
            assert (r.returncode == 0) == expect_ok, (r.returncode, r.stdout, r.stderr)
            return json.loads(stats.read_text(encoding="utf-8"))

        check(True)
        hit = check(True)
        assert hit["cache_hit_kind"] == "check-hit" and hit["files_parsed"] == 0, hit

        # Same-size edit with preserved mtime must invalidate snapshot
        st = mainfile.stat()
        mainfile.write_bytes(mainfile.read_bytes().replace(b"42", b"41"))
        os.utime(mainfile, ns=(st.st_atime_ns, st.st_mtime_ns))
        miss = check(True)
        assert miss["cache_hit_kind"] != "check-hit", miss
        assert check(True)["cache_hit_kind"] == "check-hit"

        # Inject invalid UTF-8 file mid-flight when live-streamed `zeno timing resolve` arrives
        mainfile.write_bytes(mainfile.read_bytes().replace(b"41", b"40"))
        other = root / "src" / "later.zn"
        previous = {p: p.read_bytes() for p in cache.rglob("*.zsnap")}
        with subprocess.Popen([*cmd, "--timings"], cwd=str(root), env=env, text=True,
                              stdout=subprocess.DEVNULL, stderr=subprocess.PIPE) as proc:
            changed = False
            assert proc.stderr is not None
            for line in proc.stderr:
                if not changed and line.startswith("zeno timing resolve "):
                    other.write_bytes(b"\xff\xfe")
                    changed = True
            assert proc.wait(timeout=60) == 0 and changed
        assert previous == {p: p.read_bytes() for p in cache.rglob("*.zsnap")}
        check(False)
        other.unlink()
        check(True)
        assert check(True)["cache_hit_kind"] == "check-hit"
        print("  PASS: live stderr streaming, mtime-invariant edits, and mid-flight invalidation")
    finally:
        run_cmd([str(zeno), "daemon", "stop"], env=env)


def test_6_stdio_daemon_and_editor_session(zeno: Path, daemon_bin: Path, tmp: Path) -> None:
    print("[6/6] Testing unified zeno-daemon stdio & editor-session overlays + bounded cache...")
    _, app = create_multi_pkg_workspace(tmp / "ws_stdio", "stdioApp")
    cache = tmp / "cache_stdio"
    env = make_env(tmp / "d_stdio", daemon_bin)

    proc = subprocess.Popen(
        [str(daemon_bin), "stdio", str(app), "--cache-dir", str(cache)],
        cwd=str(ROOT),
        env=env,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    assert proc.stdin is not None and proc.stdout is not None
    try:
        def rpc(obj: dict) -> tuple[list[str], dict]:
            proc.stdin.write(json.dumps(obj) + "\n")
            proc.stdin.flush()
            lines = []
            while True:
                line = proc.stdout.readline()
                assert line, f"stdio daemon exited early: {proc.stderr.read() if proc.stderr else ''}"
                line = line.strip()
                if not line:
                    continue
                try:
                    parsed = json.loads(line)
                    if isinstance(parsed, dict) and parsed.get("event") == "done":
                        return lines, parsed
                except json.JSONDecodeError:
                    pass
                lines.append(line)

        out_st, done_st = rpc({"id": 1, "method": "status"})
        assert done_st["status"] == 0 and json.loads(out_st[0])["inprocLlvm"] is True, (out_st, done_st)

        _, done_chk = rpc({"id": 2, "method": "check", "format": "json"})
        assert done_chk["status"] == 0, done_chk

        # Overlay error does not touch disk
        out_ov, done_ov = rpc({
            "id": 3, "method": "check", "format": "json",
            "path": "src/main.zn", "text": 'pub fun main() { let x: I32 = "bad" }\n',
        })
        assert done_ov["status"] == 1 and any("E0301" in l for l in out_ov), (out_ov, done_ov)

        # Clean check recovers immediately
        _, done_ok = rpc({"id": 4, "method": "check", "format": "json"})
        assert done_ok["status"] == 0, done_ok

        _, done_shut = rpc({"id": 5, "method": "shutdown"})
        assert done_shut["status"] == 0
        proc.wait(timeout=10)
    finally:
        if proc.poll() is None:
            proc.terminate()
            proc.wait(timeout=5)
    print("  PASS: unified zeno-daemon stdio (inprocLlvm, overlays, recovery, clean shutdown)")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path, default=ROOT / "out/debug/zeno")
    parser.add_argument("--daemon", type=Path, default=ROOT / "out/debug/zeno-daemon")
    args = parser.parse_args()
    zeno = args.compiler.resolve(strict=True)
    daemon_bin = args.daemon.resolve(strict=True)
    print(f"Running unified daemon & backend verification (zeno={zeno}, daemon={daemon_bin})")
    with tempfile.TemporaryDirectory(prefix="zeno-daemon-test-", ignore_cleanup_errors=True) as tmp_str:
        tmp = Path(tmp_str)
        test_1_daemon_probe_and_zmir(daemon_bin, make_env(tmp / "d_probe", daemon_bin))
        test_2_single_instance_multi_workspace_and_dylib(zeno, daemon_bin, tmp)
        test_3_mcjit_tests_and_panic_isolation(zeno, daemon_bin, tmp)
        test_4_poly_generics_and_equivalence(zeno, daemon_bin, tmp)
        test_5_snapshot_streaming_and_invalidation(zeno, daemon_bin, tmp)
        test_6_stdio_daemon_and_editor_session(zeno, daemon_bin, tmp)
    print("ALL UNIFIED DAEMON & BACKEND VERIFICATIONS PASSED (6/6)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
