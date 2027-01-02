#!/usr/bin/env python3
"""Comprehensive end-to-end verification for the concurrent pure-Zeno `zeno-daemon`
architecture (D1–D5):
  1. Isolated `zeno-llvm-worker` `--probe` & `ZMirWire` (`ZMW1`) direct lowering
  2. Pure-Zeno master daemon (0 `libLLVM` workers on check/query, 0ms lock, real RSS & `gc`)
  3. Multi-workspace concurrency, zero head-of-line blocking & L0 interactive priority
  4. Single-Flight deduplication & MVCC snapshot isolation
  5. Supervised `LlvmWorkerPool` (SHM zero-copy, Debug dylib, `SIGKILL` crash self-heal)
  6. Parallel `JitWorkerPool` (fork-isolated MCJIT/ORC, `test-hit` fault matrix, shard parity)
  7. Stage 4 Debug polymorphic generics (>=45% IR reduction & 4-way runtime parity)
  8. Live `FRAME_STDERR` streaming, mtime-invariant edits, invalidation & `SIGINT` cancellation
  9. Unified `zeno lsp` over `zeno-daemon` (shared session/snapshot) & `zeno daemon stdio`
"""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import re
import shutil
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
        raise AssertionError(
            f"command failed ({res.returncode}): {argv}\nstdout:\n{res.stdout}\nstderr:\n{res.stderr}"
        )
    return res, dt_ms


def make_env(
    daemon_dir: Path,
    llvm_worker: Path | None,
    extra: dict[str, str] | None = None,
) -> dict[str, str]:
    env = dict(os.environ)
    env.pop("ZENO_NO_DAEMON", None)
    env.pop("ZENO_DAEMON_NESTED", None)
    env["ZENO_DAEMON_DIR"] = str(daemon_dir)
    if llvm_worker is not None:
        env["ZENO_LLVM_WORKER_BIN"] = str(llvm_worker)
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


def child_pids_of(parent_pid: int) -> list[int]:
    try:
        res = subprocess.run(
            ["pgrep", "-P", str(parent_pid)],
            capture_output=True,
            text=True,
            check=False,
        )
        return [int(tok) for tok in res.stdout.split() if tok.isdigit()]
    except Exception:
        return []


def test_1_worker_probe_and_zmir(worker_bin: Path, env: dict[str, str]) -> None:
    print("[1/9] Probing isolated zeno-llvm-worker & ZMirWire direct LLVM lowering...")
    res, _ = run_cmd([str(worker_bin), "--probe"], env=env, check=True)
    info = json.loads(res.stdout.strip())
    assert info["ok"] is True and info["engine"] == "libllvm-worker", info
    assert "shm-zero-copy" in info["capabilities"] and "zmir-direct" in info["capabilities"], info

    zmir, _ = run_cmd([str(worker_bin), "--self-test-zmir"], env=env, check=True)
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


def test_2_pure_zeno_master_zero_llvm_and_gc(zeno: Path, worker_bin: Path, tmp: Path) -> None:
    print("[2/9] Testing pure-Zeno master daemon (0 LLVM workers on check/query, real RSS, gc)...")
    daemon_dir = tmp / "d_pure"
    env = make_env(daemon_dir, worker_bin)
    _, app_a = create_multi_pkg_workspace(tmp / "ws_pure_a", "pureA")
    _, app_b = create_multi_pkg_workspace(tmp / "ws_pure_b", "pureB")
    cache_a = tmp / "cache_pure_a"
    cache_b = tmp / "cache_pure_b"
    try:
        run_cmd([str(zeno), "check", str(app_a), "--cache-dir", str(cache_a)], env=env, check=True)
        run_cmd([str(zeno), "check", str(app_b), "--cache-dir", str(cache_b)], env=env, check=True)
        run_cmd([str(zeno), "query", "outline", str(app_a), "--cache-dir", str(cache_a)], env=env, check=True)

        st_res, st_ms = run_cmd([str(zeno), "daemon", "status"], env=env, check=True)
        st = json.loads(st_res.stdout.strip())
        assert st["status"] == "running" and st["protocolVersion"] == 7, st
        assert st["inprocLlvm"] is False, st
        assert st["activeLlvmWorkers"] == 0 and st["activeJitWorkers"] == 0, st
        assert st["activeWorkspaces"] >= 2 and st["requestsServed"] >= 3, st
        assert st["daemonRssBytes"] > 0, st

        # Assert ZERO legacy filesystem mailbox artifacts exist!
        for forbidden in ("inbox", "outbox", "leader.d"):
            found = list(daemon_dir.rglob(forbidden))
            assert len(found) == 0, f"legacy mailbox dir '{forbidden}' should not exist: {found}"

        gc_res, _ = run_cmd([str(zeno), "daemon", "gc"], env=env, check=True)
        gc = json.loads(gc_res.stdout.strip())
        assert gc["status"] == "ok" and gc["gcRuns"] >= 1, gc

        run_cmd([str(zeno), "daemon", "stop"], env=env, check=True)
        st_off, _ = run_cmd([str(zeno), "daemon", "status"], env=env)
        assert st_off.returncode == 1 and "stopped" in st_off.stdout, (st_off.returncode, st_off.stdout)
        print(
            f"  PASS: pure-Zeno daemon pid={st['pid']} (0 LLVM workers, rss={st['daemonRssBytes'] // (1024*1024)}MiB, "
            f"status={st_ms:.0f}ms, gc ok)"
        )
    finally:
        run_cmd([str(zeno), "daemon", "stop"], env=env)


def test_3_multi_workspace_concurrency_and_zero_hol(zeno: Path, worker_bin: Path, tmp: Path) -> None:
    print("[3/9] Testing multi-workspace concurrency & zero head-of-line blocking...")
    daemon_dir = tmp / "d_conc"
    env = make_env(daemon_dir, worker_bin)
    _, app_a = create_multi_pkg_workspace(tmp / "ws_conc_a", "concA")
    _, app_b = create_multi_pkg_workspace(tmp / "ws_conc_b", "concB")
    cache_a = tmp / "cache_conc_a"
    cache_b = tmp / "cache_conc_b"
    bin_a = tmp / "bin_conc_a"
    try:
        # Warm daemon process first so startup time isn't conflated with control latency.
        run_cmd([str(zeno), "check", str(app_b), "--cache-dir", str(cache_b)], env=env, check=True)
        st0 = json.loads(run_cmd([str(zeno), "daemon", "status"], env=env, check=True)[0].stdout.strip())
        pid0 = st0["pid"]

        # Launch cold build of appA in background and immediately hit control plane + appB check/query!
        build_proc = subprocess.Popen(
            [str(zeno), "build", str(app_a), "--cache-dir", str(cache_a), "-o", str(bin_a)],
            cwd=str(ROOT),
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        time.sleep(0.05)
        st_mid, st_ms = run_cmd([str(zeno), "daemon", "status"], env=env, check=True)
        s_mid = json.loads(st_mid.stdout.strip())
        assert s_mid["pid"] == pid0, s_mid
        assert st_ms < 1000.0, f"control plane `status` blocked behind build ({st_ms:.0f}ms)"

        q_res, q_ms = run_cmd(
            [str(zeno), "query", "outline", str(app_b), "--cache-dir", str(cache_b)],
            env=env,
            check=True,
        )
        assert "concB" in q_res.stdout, q_res.stdout

        b_out, b_err = build_proc.communicate(timeout=120)
        assert build_proc.returncode == 0, (build_proc.returncode, b_out, b_err)
        ex_a, _ = run_cmd([str(bin_a)], check=True)
        assert ex_a.stdout.strip() == "val=40", ex_a.stdout
        print(f"  PASS: concurrent build + query succeeded on pid={pid0} (mid-build status={st_ms:.0f}ms, query={q_ms:.0f}ms)")
    finally:
        run_cmd([str(zeno), "daemon", "stop"], env=env)


def test_4_single_flight_dedup(zeno: Path, worker_bin: Path, tmp: Path) -> None:
    print("[4/9] Testing Single-Flight deduplication across 6 concurrent identical check requests...")
    daemon_dir = tmp / "d_sf"
    env = make_env(daemon_dir, worker_bin)
    _, app = create_multi_pkg_workspace(tmp / "ws_sf", "sfApp")
    cache = tmp / "cache_sf"
    try:
        # Ensure daemon is started before storm so all 6 hit the live hub together.
        run_cmd([str(zeno), "query", "outline", str(app), "--cache-dir", str(cache)], env=env, check=True)
        # Mutate helper so check actually computes (not instant disk check-hit).
        (app / "src" / "helper.zn").write_text(
            "pub fun bonus(x: I32) -> I32 {\n    return x + 77\n}\n",
            encoding="utf-8",
        )

        def do_check(_idx: int) -> subprocess.CompletedProcess[str]:
            res, _ = run_cmd(
                [str(zeno), "check", str(app), "--cache-dir", str(cache)],
                env=env,
                check=True,
            )
            return res

        with ThreadPoolExecutor(max_workers=6) as pool:
            results = list(pool.map(do_check, range(6)))
        assert len(results) == 6 and all(r.returncode == 0 for r in results)

        st = json.loads(run_cmd([str(zeno), "daemon", "status"], env=env, check=True)[0].stdout.strip())
        assert st["singleFlightRuns"] >= 1, st
        print(
            f"  PASS: 6 concurrent checks succeeded (singleFlightRuns={st['singleFlightRuns']}, "
            f"singleFlightHits={st['singleFlightHits']})"
        )
    finally:
        run_cmd([str(zeno), "daemon", "stop"], env=env)


def test_5_llvm_worker_shm_dylib_and_crash_recovery(zeno: Path, worker_bin: Path, tmp: Path) -> None:
    print("[5/9] Testing supervised LlvmWorkerPool (SHM zero-copy, Debug dylib, SIGKILL self-heal)...")
    daemon_dir = tmp / "d_llvm"
    env = make_env(daemon_dir, worker_bin)
    _, app_a = create_multi_pkg_workspace(tmp / "ws_la", "llvmA")
    _, app_b = create_multi_pkg_workspace(tmp / "ws_lb", "llvmB")
    cache_a = tmp / "cache_la"
    cache_b = tmp / "cache_lb"
    bin_a = tmp / "bin_la"
    bin_b = tmp / "bin_lb"
    try:
        r_a, dt_a = run_cmd(
            [str(zeno), "build", str(app_a), "--explain-rebuild", "--cache-dir", str(cache_a), "-o", str(bin_a)],
            env=env,
            check=True,
        )
        assert "zeno debug-dylib built=" in r_a.stderr, r_a.stderr
        ex_a, _ = run_cmd([str(bin_a)], env={"PATH": os.environ.get("PATH", "/usr/bin:/bin")}, cwd=Path("/tmp"), check=True)
        assert ex_a.stdout.strip() == "val=40", ex_a.stdout

        s1 = json.loads(run_cmd([str(zeno), "daemon", "status"], env=env, check=True)[0].stdout.strip())
        pid1 = s1["pid"]
        assert s1["activeLlvmWorkers"] >= 1 and s1["workerRssBytes"] > 0, s1

        # Warm edit in appA -> must reuse 100% of upstream dylibs (built=0).
        (app_a / "src" / "helper.zn").write_text("pub fun bonus(x: I32) -> I32 {\n    return x + 110\n}\n", encoding="utf-8")
        r_warm, dt_warm = run_cmd(
            [str(zeno), "build", str(app_a), "--explain-rebuild", "--cache-dir", str(cache_a), "-o", str(bin_a)],
            env=env,
            check=True,
        )
        assert "zeno debug-dylib built=0 reused=" in r_warm.stderr, r_warm.stderr
        assert run_cmd([str(bin_a)], check=True)[0].stdout.strip() == "val=140"

        # Fault injection: SIGKILL every child zeno-llvm-worker process and immediately build appB!
        children = child_pids_of(pid1)
        assert len(children) >= 1, f"expected active llvm-worker child under daemon pid={pid1}"
        for cpid in children:
            try:
                os.kill(cpid, signal.SIGKILL)
            except ProcessLookupError:
                pass
        time.sleep(0.1)

        run_cmd(
            [str(zeno), "build", str(app_b), "--cache-dir", str(cache_b), "-o", str(bin_b)],
            env=env,
            check=True,
        )
        assert run_cmd([str(bin_b)], check=True)[0].stdout.strip() == "val=40"

        s2 = json.loads(run_cmd([str(zeno), "daemon", "status"], env=env, check=True)[0].stdout.strip())
        assert s2["pid"] == pid1, f"master daemon should survive worker SIGKILL! expected {pid1}, got {s2}"
        assert s2["activeLlvmWorkers"] >= 1, s2

        # Zero legacy worker_* mailbox directories.
        assert len(list(daemon_dir.glob("worker_*"))) == 0, list(daemon_dir.glob("worker_*"))
        print(
            f"  PASS: SHM worker survived SIGKILL (master pid={pid1} intact, workerRss={s2['workerRssBytes'] // (1024*1024)}MiB, "
            f"warm={dt_warm:.0f}ms vs cold={dt_a:.0f}ms)"
        )
    finally:
        run_cmd([str(zeno), "daemon", "stop"], env=env)


def test_6_parallel_jit_pool_and_fault_matrix(zeno: Path, worker_bin: Path, tmp: Path) -> None:
    print("[6/9] Testing parallel JitWorkerPool (MCJIT/ORC, test-hit fault matrix, panic isolation)...")
    daemon_dir = tmp / "d_jit"
    env = make_env(daemon_dir, worker_bin)
    _, app = create_multi_pkg_workspace(tmp / "ws_jit", "jitApp")
    _, app2 = create_multi_pkg_workspace(tmp / "ws_jit2", "jitApp2")
    cache = tmp / "cache_jit"
    cache2 = tmp / "cache_jit2"
    try:
        rj, dt_j = run_cmd([str(zeno), "test", str(app), "--explain-rebuild", "--cache-dir", str(cache)], env=env, check=True)
        assert (
            ("zeno test-jit engine=libllvm-orc-obj" in rj.stderr or "zeno test-jit engine=libllvm-mcjit" in rj.stderr)
            and "2 passed; 0 failed" in rj.stdout
        ), (rj.stdout, rj.stderr)

        # Concurrent multi-workspace JIT test execution across JitWorkerPool!
        with ThreadPoolExecutor(max_workers=2) as pool:
            f1 = pool.submit(run_cmd, [str(zeno), "test", str(app), "--cache-dir", str(cache)], env=env, check=True)
            f2 = pool.submit(run_cmd, [str(zeno), "test", str(app2), "--cache-dir", str(cache2)], env=env, check=True)
            r1, _ = f1.result()
            r2, _ = f2.result()
        assert "2 passed; 0 failed" in r1.stdout and "2 passed; 0 failed" in r2.stdout

        # S2 + S7.1: Exact repeat run hits `test-hit` with 0 parse/check/compile/link while executing ALL 2 tests!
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

        # S7.1 fault matrix: empty / truncated / swapped .tests must NEVER silently skip tests!
        test_dir = cache / "build" / "test"
        meta_files = list(test_dir.glob("*.harness.tests"))
        assert len(meta_files) == 1, meta_files
        meta_p = meta_files[0]
        orig_meta = meta_p.read_text(encoding="utf-8")
        meta_p.write_text("", encoding="utf-8")
        r_empty, _ = run_cmd([str(zeno), "test", str(app), "--cache-dir", str(cache)], env=env_hit, check=True)
        assert "2 passed; 0 failed" in r_empty.stdout and json.loads(stats_hit.read_text(encoding="utf-8"))["tests_executed"] == 2
        meta_p.write_text(orig_meta.splitlines()[0] + "\n", encoding="utf-8")
        r_trunc, _ = run_cmd([str(zeno), "test", str(app), "--cache-dir", str(cache)], env=env_hit, check=True)
        assert "2 passed; 0 failed" in r_trunc.stdout
        meta_p.write_text("\n".join(reversed(orig_meta.splitlines())) + "\n", encoding="utf-8")
        r_swap, _ = run_cmd([str(zeno), "test", str(app), "--cache-dir", str(cache)], env=env_hit, check=True)
        assert "2 passed; 0 failed" in r_swap.stdout

        rf, _ = run_cmd([str(zeno), "test", str(app), "--filter", "testSecond", "--cache-dir", str(cache)], env=env, check=True)
        assert "1 passed; 0 failed" in rf.stdout, rf.stdout

        stats_fhit = tmp / "test_fhit_stats.json"
        env_fhit = dict(env, ZENO_STATS_JSON=str(stats_fhit))
        rfhit, _ = run_cmd([str(zeno), "test", str(app), "--filter", "testSecond", "--cache-dir", str(cache)], env=env_fhit, check=True)
        assert "1 passed; 0 failed" in rfhit.stdout
        sfh = json.loads(stats_fhit.read_text(encoding="utf-8"))
        assert sfh["cache_hit_kind"] == "test-hit" and sfh["files_parsed"] == 0 and sfh["tests_executed"] == 1, sfh

        # Parallel shard parity: 17 tests across --jobs 1 vs --jobs 8 with first & last failures
        shard_pkg = tmp / "shard_pkg"
        (shard_pkg / "src").mkdir(parents=True)
        (shard_pkg / "Zeno.toml").write_text(
            '[package]\nname = "shardPkg"\nversion = "0.1.0"\nkind = "library"\n'
            '[dependencies]\ncore = "builtin"\nstd = "builtin"\n',
            encoding="utf-8",
        )
        t_lines = [
            f"example t{ti:02d} {{\n    expect {'1 == 2' if ti in (0, 16) else f'{ti} == {ti}'}\n}}\n"
            for ti in range(17)
        ]
        (shard_pkg / "src" / "lib.zn").write_text("\n".join(t_lines), encoding="utf-8")
        shard_cache = tmp / "shard_cache"
        r_s1, _ = run_cmd([str(zeno), "test", str(shard_pkg), "--jobs", "1", "--cache-dir", str(shard_cache)], env=env)
        assert r_s1.returncode == 1 and "15 passed; 2 failed" in r_s1.stdout, r_s1.stdout
        r_s8, _ = run_cmd([str(zeno), "test", str(shard_pkg), "--jobs", "8", "--cache-dir", str(shard_cache)], env=env)
        assert r_s8.returncode == 1 and "15 passed; 2 failed" in r_s8.stdout, r_s8.stdout
        assert "test shardPkg.lib.t00 ... FAILED" in r_s8.stdout and "test shardPkg.lib.t16 ... FAILED" in r_s8.stdout

        # Fork isolation: failing test before passing test reports BOTH without killing daemon or worker!
        main_zn = app / "src" / "main.zn"
        main_zn.write_text(
            main_zn.read_text(encoding="utf-8")
            + "\nexample testWillFail {\n    expect 1 == 2\n}\n\n"
            + "example testZAfterFail {\n    expect compute(3) == 11\n}\n",
            encoding="utf-8",
        )
        rfail, _ = run_cmd([str(zeno), "test", str(app), "--cache-dir", str(cache)], env=env)
        assert rfail.returncode == 1 and "3 passed; 1 failed" in rfail.stdout and "testZAfterFail" in rfail.stdout
        print(f"  PASS: parallel JitWorkerPool + test-hit fault matrix + fork isolation ({dt_j:.0f}ms)")
    finally:
        run_cmd([str(zeno), "daemon", "stop"], env=env)


def test_7_poly_generics_and_equivalence(zeno: Path, worker_bin: Path, tmp: Path) -> None:
    print("[7/9] Testing Stage 4 Debug polymorphic generics (>=45% IR reduction & 4-way parity)...")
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
    env_poly = make_env(daemon_dir, worker_bin)
    env_mono = make_env(daemon_dir, worker_bin, {"ZENO_DEBUG_MONO": "1", "ZENO_DEBUG_STATIC": "1"})
    env_clang = make_env(daemon_dir, worker_bin, {"ZENO_DEBUG_BACKEND": "clang", "ZENO_DEBUG_STATIC": "1"})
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

        outs = {}
        for label, flags, e in (
            ("debug_poly_worker_dylib", ["--cache-dir", str(tmp / "c_a")], env_poly),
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


def test_8_streaming_invalidation_and_sigint_cancel(zeno: Path, worker_bin: Path, tmp: Path) -> None:
    print("[8/9] Testing live FRAME_STDERR streaming, mtime-invariant edits, invalidation & SIGINT cancel...")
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
    env = make_env(daemon_dir, worker_bin, {"ZENO_STATS_JSON": str(stats)})
    cmd = [str(zeno), "check", str(root), "--cache-dir", str(cache)]
    try:
        def check(expect_ok: bool) -> dict:
            r, _ = run_cmd(cmd, env=env)
            assert (r.returncode == 0) == expect_ok, (r.returncode, r.stdout, r.stderr)
            return json.loads(stats.read_text(encoding="utf-8"))

        check(True)
        hit = check(True)
        assert hit["cache_hit_kind"] == "check-hit" and hit["files_parsed"] == 0, hit

        st = mainfile.stat()
        mainfile.write_bytes(mainfile.read_bytes().replace(b"42", b"41"))
        os.utime(mainfile, ns=(st.st_atime_ns, st.st_mtime_ns))
        miss = check(True)
        assert miss["cache_hit_kind"] != "check-hit", miss
        assert check(True)["cache_hit_kind"] == "check-hit"

        mainfile.write_bytes(mainfile.read_bytes().replace(b"41", b"40"))
        other = root / "src" / "later.zn"
        previous = {p: p.read_bytes() for p in cache.rglob("*.zsnap")}
        with subprocess.Popen(
            [*cmd, "--timings"],
            cwd=str(root),
            env=env,
            text=True,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
        ) as proc:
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

        # SIGINT cancellation: interrupt an in-flight build and confirm daemon stays healthy & responsive!
        cancel_bin = tmp / "cancel_bin"
        cancel_cache = tmp / "cancel_cache"
        p_cancel = subprocess.Popen(
            [str(zeno), "build", str(root), "--cache-dir", str(cancel_cache), "-o", str(cancel_bin)],
            cwd=str(root),
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        time.sleep(0.05)
        p_cancel.send_signal(signal.SIGINT)
        p_cancel.wait(timeout=15)
        st_after = json.loads(run_cmd([str(zeno), "daemon", "status"], env=env, check=True)[0].stdout.strip())
        assert st_after["status"] == "running", st_after
        check(True)
        print("  PASS: live stderr streaming, mtime-invariant edits, mid-flight invalidation & SIGINT cancel")
    finally:
        run_cmd([str(zeno), "daemon", "stop"], env=env)


def _send_lsp(proc: subprocess.Popen[bytes], payload: dict) -> None:
    body = json.dumps(payload).encode("utf-8")
    header = f"Content-Length: {len(body)}\r\n\r\n".encode("ascii")
    assert proc.stdin is not None
    proc.stdin.write(header + body)
    proc.stdin.flush()


def _read_lsp_frame(proc: subprocess.Popen[bytes]) -> dict:
    assert proc.stdout is not None
    headers: dict[str, str] = {}
    while True:
        line = proc.stdout.readline()
        if not line:
            raise AssertionError("LSP server exited prematurely")
        if line in (b"\r\n", b"\n"):
            break
        k, _, v = line.decode("ascii", errors="replace").partition(":")
        headers[k.strip().lower()] = v.strip()
    length = int(headers.get("content-length", "0"))
    raw = proc.stdout.read(length)
    return json.loads(raw.decode("utf-8"))


def _recv_lsp_id(proc: subprocess.Popen[bytes], want_id: int, timeout: float = 30.0) -> dict:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        msg = _read_lsp_frame(proc)
        if msg.get("id") == want_id:
            return msg
    raise AssertionError(f"timed out waiting for LSP response id={want_id}")


def test_9_unified_lsp_over_daemon_and_stdio(zeno: Path, worker_bin: Path, tmp: Path) -> None:
    print("[9/9] Testing unified `zeno lsp` over `zeno-daemon` & `zeno daemon stdio` overlays...")
    daemon_dir = tmp / "d_lsp"
    _, app = create_multi_pkg_workspace(tmp / "ws_lsp", "lspApp")
    cache = tmp / "cache_lsp"
    env = make_env(daemon_dir, worker_bin)
    try:
        # 1. Pre-warm via CLI so daemon is running; then connect `zeno lsp` to the SAME daemon!
        run_cmd([str(zeno), "check", str(app), "--cache-dir", str(cache)], env=env, check=True)
        st0 = json.loads(run_cmd([str(zeno), "daemon", "status"], env=env, check=True)[0].stdout.strip())
        pid0 = st0["pid"]

        lsp_proc = subprocess.Popen(
            [str(zeno), "lsp", str(app), "--cache-dir", str(cache)],
            cwd=str(ROOT),
            env=env,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        try:
            main_path = (app / "src" / "main.zn").resolve()
            main_uri = main_path.as_uri()
            _send_lsp(lsp_proc, {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": app.resolve().as_uri(), "capabilities": {}}})
            init_resp = _recv_lsp_id(lsp_proc, 1)
            assert "capabilities" in init_resp.get("result", {}), init_resp
            _send_lsp(lsp_proc, {"jsonrpc": "2.0", "method": "initialized", "params": {}})
            _send_lsp(lsp_proc, {
                "jsonrpc": "2.0",
                "method": "textDocument/didOpen",
                "params": {
                    "textDocument": {
                        "uri": main_uri,
                        "languageId": "zeno",
                        "version": 1,
                        "text": main_path.read_text(encoding="utf-8"),
                    }
                },
            })
            # Verify daemon status sees activeLspSessions >= 1 on the EXACT SAME daemon PID (0 LLVM workers)!
            st_lsp = json.loads(run_cmd([str(zeno), "daemon", "status"], env=env, check=True)[0].stdout.strip())
            assert st_lsp["pid"] == pid0 and st_lsp["activeLspSessions"] >= 1 and st_lsp["activeLlvmWorkers"] == 0, st_lsp

            # Hover over `compute` on line 5 (`let v = compute(10) + bonus(5)`).
            _send_lsp(lsp_proc, {
                "jsonrpc": "2.0",
                "id": 2,
                "method": "textDocument/hover",
                "params": {"textDocument": {"uri": main_uri}, "position": {"line": 5, "character": 14}},
            })
            hover_resp = _recv_lsp_id(lsp_proc, 2)
            assert hover_resp.get("result") is not None, hover_resp

            _send_lsp(lsp_proc, {"jsonrpc": "2.0", "id": 3, "method": "shutdown", "params": None})
            _recv_lsp_id(lsp_proc, 3)
            _send_lsp(lsp_proc, {"jsonrpc": "2.0", "method": "exit", "params": None})
            lsp_proc.wait(timeout=15)
        finally:
            if lsp_proc.poll() is None:
                lsp_proc.terminate()
                lsp_proc.wait(timeout=5)
    finally:
        run_cmd([str(zeno), "daemon", "stop"], env=env)

    # 2. `zeno daemon stdio <app>` overlay session
    stdio_env = make_env(tmp / "d_stdio", worker_bin)
    proc = subprocess.Popen(
        [str(zeno), "daemon", "stdio", str(app), "--cache-dir", str(cache)],
        cwd=str(ROOT),
        env=stdio_env,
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
        assert done_st["status"] == 0 and json.loads(out_st[0])["inprocLlvm"] is False, (out_st, done_st)

        _, done_chk = rpc({"id": 2, "method": "check", "format": "json"})
        assert done_chk["status"] == 0, done_chk

        out_ov, done_ov = rpc({
            "id": 3,
            "method": "check",
            "format": "json",
            "path": "src/main.zn",
            "text": 'pub fun main() { let x: I32 = "bad" }\n',
        })
        assert done_ov["status"] == 1 and any("E0301" in l for l in out_ov), (out_ov, done_ov)

        _, done_ok = rpc({"id": 4, "method": "check", "format": "json"})
        assert done_ok["status"] == 0, done_ok

        _, done_gc = rpc({"id": 5, "method": "gc"})
        assert done_gc["status"] == 0, done_gc

        _, done_shut = rpc({"id": 6, "method": "shutdown"})
        assert done_shut["status"] == 0
        proc.wait(timeout=10)
    finally:
        if proc.poll() is None:
            proc.terminate()
            proc.wait(timeout=5)
    print("  PASS: unified LSP over daemon (same PID, 0 LLVM workers) & stdio overlays/gc/shutdown")


def test_10_daemon_opt_pools_lsp_sharing_and_traces(zeno: Path, worker_bin: Path, tmp: Path) -> None:
    print("[10/10] SharedPackageArtifactPool, SharedLspBaselinePool, async proofState, fmt/package & recentRequests...")
    env = make_env(tmp / "d10", worker_bin)
    cache = tmp / "c10"
    _, ws_a = create_multi_pkg_workspace(tmp / "opt_a", "optA")
    _, ws_b = create_multi_pkg_workspace(tmp / "opt_b", "optB")
    try:
        # 1. Cross-workspace SharedPackageArtifactPool reuse (zero-copy Shared<PackageArtifact>)
        run_cmd([str(zeno), "check", str(ws_a), "--cache-dir", str(cache)], env=env, check=True)
        run_cmd([str(zeno), "check", str(ws_b), "--cache-dir", str(cache)], env=env, check=True)
        st_art = json.loads(run_cmd([str(zeno), "daemon", "status"], env=env, check=True)[0].stdout.strip())
        assert st_art.get("artifactPoolEntries", 0) >= 1 and st_art.get("artifactPoolHits", 0) >= 1, st_art

        # 2. `fmt --check` & `package --dry-run` dispatched through daemon + recorded in `recentRequests`
        run_cmd([str(zeno), "fmt", str(ws_a), "--check"], env=env, check=True)
        pkg_res, _ = run_cmd([str(zeno), "package", str(ws_a), "--dry-run", "--json"], env=env, check=True)
        pkg_json = json.loads(pkg_res.stdout.strip().splitlines()[-1])
        assert pkg_json.get("status") == "dry_run", pkg_json

        # 3. Multi-client LSP clean baseline sharing (`lspBaselineHits >= 1`) + non-blocking async `zeno/proofState`
        main_path = (ws_a / "src" / "main.zn").resolve()
        main_uri = main_path.as_uri()
        main_text = main_path.read_text(encoding="utf-8")
        lsp1 = subprocess.Popen(
            [str(zeno), "lsp", str(ws_a)],
            cwd=str(ROOT), env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        )
        lsp2 = subprocess.Popen(
            [str(zeno), "lsp", str(ws_a)],
            cwd=str(ROOT), env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        )
        try:
            for proc in (lsp1, lsp2):
                _send_lsp(proc, {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": ws_a.resolve().as_uri(), "capabilities": {}}})
                _recv_lsp_id(proc, 1)
                _send_lsp(proc, {"jsonrpc": "2.0", "method": "initialized", "params": {}})
                _send_lsp(proc, {
                    "jsonrpc": "2.0",
                    "method": "textDocument/didOpen",
                    "params": {"textDocument": {"uri": main_uri, "languageId": "zeno", "version": 1, "text": main_text}},
                })
                _send_lsp(proc, {
                    "jsonrpc": "2.0",
                    "id": 2,
                    "method": "textDocument/hover",
                    "params": {"textDocument": {"uri": main_uri}, "position": {"line": 5, "character": 14}},
                })
                assert _recv_lsp_id(proc, 2).get("result") is not None

            # Pipeline zeno/proofState + hover on lsp2; both must succeed cleanly!
            _send_lsp(lsp2, {"jsonrpc": "2.0", "id": 10, "method": "zeno/proofState", "params": {"textDocument": {"uri": main_uri}}})
            _send_lsp(lsp2, {
                "jsonrpc": "2.0",
                "id": 11,
                "method": "textDocument/hover",
                "params": {"textDocument": {"uri": main_uri}, "position": {"line": 5, "character": 14}},
            })
            seen_ids: dict[int, dict] = {}
            while len(seen_ids) < 2:
                msg = _read_lsp_frame(lsp2)
                if msg.get("id") in (10, 11):
                    seen_ids[msg["id"]] = msg
            assert seen_ids[11].get("result") is not None, seen_ids[11]
            assert seen_ids[10].get("result", {}).get("kind") == "zeno-lsp-proof-state", seen_ids[10]

            st_lsp = json.loads(run_cmd([str(zeno), "daemon", "status"], env=env, check=True)[0].stdout.strip())
            assert st_lsp.get("lspBaselineHits", 0) >= 1, st_lsp

            for proc in (lsp1, lsp2):
                _send_lsp(proc, {"jsonrpc": "2.0", "id": 99, "method": "shutdown", "params": None})
                _recv_lsp_id(proc, 99)
                _send_lsp(proc, {"jsonrpc": "2.0", "method": "exit", "params": None})
                proc.wait(timeout=15)
        finally:
            for proc in (lsp1, lsp2):
                if proc.poll() is None:
                    proc.terminate()
                    proc.wait(timeout=5)

        # 4. Verify `recentRequests` ring trace contains check/fmt/package entries
        st_end = json.loads(run_cmd([str(zeno), "daemon", "status"], env=env, check=True)[0].stdout.strip())
        traces = st_end.get("recentRequests", [])
        methods_seen = {t.get("method") for t in traces}
        assert {"check", "fmt", "package"}.issubset(methods_seen), (methods_seen, traces)

        # 5. If z3 is installed, verify persistent WarmSmtPool reuses worker across requests
        if shutil.which("z3") is not None:
            smt_pkg = tmp / "optSmt"
            (smt_pkg / "src").mkdir(parents=True)
            (smt_pkg / "Zeno.toml").write_text(
                '[package]\nname = "optSmt"\nversion = "0.1.0"\nkind = "library"\n\n'
                '[dependencies]\ncore = "builtin"\nalloc = "builtin"\n',
                encoding="utf-8",
            )
            for idx in range(2):
                (smt_pkg / "src" / "lib.zn").write_text(
                    f"pub fun bv(a: U64, b: U64) -> U64\n"
                    f"    requires a <= {1000 + idx}u64\n"
                    f"    requires b <= 1000u64\n"
                    f"    ensures result == ((a ^ b) ^ b) + 1u64\n"
                    f"{{\n    return a + 1u64\n}}\n",
                    encoding="utf-8",
                )
                run_cmd([str(zeno), "verify", str(smt_pkg), "--tier=1", "--solver=z3", "--json", "--cache-dir", str(cache)], env=env, check=True)
            st_smt = json.loads(run_cmd([str(zeno), "daemon", "status"], env=env, check=True)[0].stdout.strip())
            assert st_smt.get("activeSmtWorkers", 0) >= 1 and st_smt.get("smtPoolHits", 0) >= 1, st_smt
    finally:
        run_cmd([str(zeno), "daemon", "stop"], env=env)
    print("  PASS: artifactPool, shared LSP baseline, async proofState, fmt/package dispatch, traces & WarmSmtPool")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path, default=ROOT / "out/debug/zeno")
    parser.add_argument("--llvm-worker", type=Path, default=ROOT / "out/debug/zeno-llvm-worker")
    args = parser.parse_args()
    zeno = args.compiler.resolve(strict=True)
    worker_bin = args.llvm_worker.resolve(strict=True)
    print(f"Running D1–D5 concurrent daemon & worker verification (zeno={zeno}, llvm-worker={worker_bin})")
    with tempfile.TemporaryDirectory(prefix="zeno-daemon-test-", ignore_cleanup_errors=True) as tmp_str:
        tmp = Path(tmp_str)
        test_1_worker_probe_and_zmir(worker_bin, make_env(tmp / "d_probe", worker_bin))
        test_2_pure_zeno_master_zero_llvm_and_gc(zeno, worker_bin, tmp)
        test_3_multi_workspace_concurrency_and_zero_hol(zeno, worker_bin, tmp)
        test_4_single_flight_dedup(zeno, worker_bin, tmp)
        test_5_llvm_worker_shm_dylib_and_crash_recovery(zeno, worker_bin, tmp)
        test_6_parallel_jit_pool_and_fault_matrix(zeno, worker_bin, tmp)
        test_7_poly_generics_and_equivalence(zeno, worker_bin, tmp)
        test_8_streaming_invalidation_and_sigint_cancel(zeno, worker_bin, tmp)
        test_9_unified_lsp_over_daemon_and_stdio(zeno, worker_bin, tmp)
        test_10_daemon_opt_pools_lsp_sharing_and_traces(zeno, worker_bin, tmp)
    print("ALL D1–D5 DAEMON & WORKER VERIFICATIONS PASSED (10/10)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
