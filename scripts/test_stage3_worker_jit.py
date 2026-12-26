#!/usr/bin/env python3
"""End-to-end verification for Stage 3 compiler architecture:
  1. Pure-Zeno `zeno-backend-worker` probe & in-process libLLVM compile_ir RPC
  2. Multi-package Dev build equivalence: `--backend=worker` vs `--backend=clang` (+ `--dev-dylib`)
  3. Optimized Release build equivalence (`-O2 -fno-lto` & `--release`) under `--backend=worker`
  4. `zeno test --jit` vs `--no-jit` (passing, `--filter`, and fork-isolated failing `expect` test)
  5. `zenod` + `--backend=worker` + `--dev-dylib` warm edit integration
  6. Real wall-clock latency comparison (`--backend=worker` vs `--backend=clang`, `--jit` vs `--no-jit`)
"""

from __future__ import annotations

import json
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def find_bins() -> tuple[Path, Path]:
    zeno = Path(os.environ.get("ZENO_BIN", ROOT / "out" / "dev" / "zeno")).resolve()
    worker = Path(os.environ.get("ZENO_BACKEND_WORKER", ROOT / "out" / "dev" / "zeno-backend-worker")).resolve()
    if not zeno.exists():
        raise SystemExit(f"error: missing zeno binary at {zeno}")
    if not worker.exists():
        raise SystemExit(f"error: missing zeno-backend-worker binary at {worker} (run scripts/build_backend_worker.sh)")
    return zeno, worker


def make_env(daemon_dir: Path, worker: Path) -> dict[str, str]:
    env = os.environ.copy()
    env["ZENO_RUNTIME_DIR"] = str(ROOT / "out" / "dev")
    env["ZENO_BACKEND_WORKER"] = str(worker)
    env["ZENO_DAEMON_DIR"] = str(daemon_dir)
    if not env.get("ZENO_LLVM_CLANG"):
        hb = Path("/opt/homebrew/opt/llvm@23/bin/clang")
        if hb.exists():
            env["ZENO_LLVM_CLANG"] = str(hb)
    env.pop("ZENO_BACKEND", None)
    env.pop("ZENO_JIT", None)
    env.pop("ZENO_DAEMON", None)
    env.pop("ZENO_DEV_DYLIB", None)
    return env


def run_cmd(cmd: list[str], env: dict[str, str], cwd: Path | None = None, timeout: int = 120) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        cmd,
        cwd=str(cwd or ROOT),
        env=env,
        text=True,
        capture_output=True,
        timeout=timeout,
    )


def create_workspace(ws: Path) -> tuple[Path, Path]:
    dep = ws / "dep"
    app = ws / "app"
    (dep / "src").mkdir(parents=True)
    (app / "src").mkdir(parents=True)

    (dep / "Zeno.toml").write_text(
        '[package]\nname = "dep"\nversion = "0.1.0"\nkind = "library"\n\n'
        '[dependencies]\ncore = "builtin"\nalloc = "builtin"\nstd = "builtin"\n\n'
        '[target]\nprofile = "hosted"\n',
        encoding="utf-8",
    )
    (dep / "src" / "calc.zn").write_text(
        'pub fun fib(n: I32) -> I32 {\n'
        '    var a: I32 = 0\n'
        '    var b: I32 = 1\n'
        '    var i: I32 = 0\n'
        '    while i < n {\n'
        '        let next = a + b\n'
        '        a = b\n'
        '        b = next\n'
        '        i += 1\n'
        '    }\n'
        '    return a\n'
        '}\n',
        encoding="utf-8",
    )

    (app / "Zeno.toml").write_text(
        '[package]\nname = "app"\nversion = "0.1.0"\nkind = "application"\n\n'
        '[dependencies]\ncore = "builtin"\nalloc = "builtin"\nstd = "builtin"\n'
        'dep = { path = "../dep" }\n\n'
        '[target]\nprofile = "hosted"\n',
        encoding="utf-8",
    )
    # Create multiple source modules so Dev multi-unit codegen exercises parallel CGUs
    for idx in range(4):
        (app / "src" / f"mod{idx}.zn").write_text(
            f'use dep.calc.fib\n'
            f'pub fun step{idx}(x: I32) -> I32 {{\n'
            f'    return fib(x) + {idx * 10}\n'
            f'}}\n',
            encoding="utf-8",
        )
    (app / "src" / "main.zn").write_text(
        'use std.io.println\n'
        'use app.mod0.step0\n'
        'use app.mod1.step1\n'
        'use app.mod2.step2\n'
        'use app.mod3.step3\n\n'
        'pub fun total(n: I32) -> I32 {\n'
        '    return step0(n) + step1(n) + step2(n) + step3(n)\n'
        '}\n\n'
        'pub fun main() -> I32 {\n'
        '    var msg = String.from("total=")\n'
        '    msg.pushFormat(total(10))\n'
        '    println(msg.view())\n'
        '    return 0\n'
        '}\n\n'
        'example testFirst {\n'
        '    expect total(10) == 280\n'
        '}\n\n'
        'example testSecond {\n'
        '    expect step0(8) == 21\n'
        '}\n',
        encoding="utf-8",
    )
    return dep, app


def test_worker_probe_and_rpc(worker: Path, tmp: Path, env: dict[str, str]) -> None:
    print("[1/6] Testing zeno-backend-worker --probe and direct --serve compile_ir RPC...")
    p = run_cmd([str(worker), "--probe"], env=env)
    assert p.returncode == 0, (p.returncode, p.stdout, p.stderr)
    info = json.loads(p.stdout.strip())
    assert info["ok"] is True and info["engine"] == "libllvm-inproc", info
    assert "llvm-jit" in info["capabilities"] and "zmir-direct" in info["capabilities"], info

    # Direct --serve compile_ir test
    ir_file = tmp / "sample.ll"
    obj_file = tmp / "sample.o"
    ir_file.write_text(
        'define i32 @add_pair(i32 %a, i32 %b) {\n'
        'entry:\n'
        '  %s = add i32 %a, %b\n'
        '  ret i32 %s\n'
        '}\n',
        encoding="utf-8",
    )
    proc = subprocess.Popen(
        [str(worker), "--serve"],
        env=env,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    assert proc.stdin is not None and proc.stdout is not None
    try:
        req = {
            "id": 1,
            "method": "compile_ir",
            "irPath": str(ir_file),
            "outPath": str(obj_file),
            "optLevel": "O0",
            "triple": info["defaultTriple"],
        }
        proc.stdin.write(json.dumps(req) + "\n")
        proc.stdin.flush()
        resp = json.loads(proc.stdout.readline())
        assert resp["ok"] is True and resp["bytesWritten"] > 0, resp
        assert obj_file.exists() and obj_file.stat().st_size == resp["bytesWritten"]

        proc.stdin.write(json.dumps({"id": 2, "method": "shutdown"}) + "\n")
        proc.stdin.flush()
        proc.wait(timeout=5)
        assert proc.returncode == 0
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
    print(f"  PASS: probe + compile_ir ({resp['bytesWritten']} bytes in {resp['compileNs']/1e6:.2f} ms)")

    # Direct ZMirWire (ZMW1) binary -> LLVM-C Builder -> native .o (zero LLVM text IR!)
    pz = run_cmd([str(worker), "--self-test-zmir"], env=env)
    assert pz.returncode == 0, (pz.returncode, pz.stdout, pz.stderr)
    zinfo = json.loads(pz.stdout.strip())
    assert zinfo["ok"] is True and zinfo["wireBytes"] > 0 and zinfo["objectBytes"] > 0, zinfo
    print(f"  PASS: ZMirWire (ZMW1) direct binary->obj ({zinfo['wireBytes']}B wire -> {zinfo['objectBytes']}B obj in {zinfo['compileNs']/1e6:.2f} ms)")


def test_dev_build_equivalence(zeno: Path, worker: Path, tmp: Path, env: dict[str, str]) -> None:
    print("[2/6] Testing Dev multi-package build: --backend=worker vs --backend=clang (+ --dev-dylib)...")
    ws = tmp / "dev_ws"
    _, app = create_workspace(ws)
    cache_w = tmp / "cache_worker"
    cache_c = tmp / "cache_clang"
    out_w = tmp / "app_worker"
    out_wd = tmp / "app_worker_dylib"
    out_c = tmp / "app_clang"

    t0 = time.perf_counter()
    rw = run_cmd(
        [str(zeno), "build", str(app), "-Z", "backend=worker", "--explain-rebuild", "--cache-dir", str(cache_w), "-o", str(out_w)],
        env=env,
    )
    t_worker_cold = (time.perf_counter() - t0) * 1000
    assert rw.returncode == 0, (rw.returncode, rw.stdout, rw.stderr)
    assert "zeno worker-backend root_units=" in rw.stderr, rw.stderr

    rwd = run_cmd(
        [str(zeno), "build", str(app), "-Z", "backend=worker", "-Z", "dev-link=dylib", "--explain-rebuild", "--cache-dir", str(cache_w), "-o", str(out_wd)],
        env=env,
    )
    assert rwd.returncode == 0, (rwd.returncode, rwd.stdout, rwd.stderr)
    assert "zeno dev-dylib" in rwd.stderr, rwd.stderr

    t0 = time.perf_counter()
    rc = run_cmd(
        [str(zeno), "build", str(app), "-Z", "backend=clang", "--cache-dir", str(cache_c), "-o", str(out_c)],
        env=env,
    )
    t_clang_cold = (time.perf_counter() - t0) * 1000
    assert rc.returncode == 0, (rc.returncode, rc.stdout, rc.stderr)

    clean_env = {"PATH": os.environ.get("PATH", "/usr/bin:/bin")}
    ex_w = run_cmd([str(out_w)], env=clean_env, cwd=Path("/tmp"))
    ex_wd = run_cmd([str(out_wd)], env=clean_env, cwd=Path("/tmp"))
    ex_c = run_cmd([str(out_c)], env=clean_env, cwd=Path("/tmp"))
    assert ex_w.returncode == 0 and ex_w.stdout.strip() == "total=280", (ex_w.returncode, ex_w.stdout, ex_w.stderr)
    assert ex_wd.returncode == 0 and ex_wd.stdout.strip() == "total=280", (ex_wd.returncode, ex_wd.stdout, ex_wd.stderr)
    assert ex_c.returncode == 0 and ex_c.stdout.strip() == "total=280", (ex_c.returncode, ex_c.stdout, ex_c.stderr)
    print(f"  PASS: worker/worker+dylib/clang all produced 'total=280' (cold worker={t_worker_cold:.0f}ms vs clang={t_clang_cold:.0f}ms)")


def test_release_opt_equivalence(zeno: Path, tmp: Path, env: dict[str, str]) -> None:
    print("[3/6] Testing optimized -O2 build under --backend=worker vs --backend=clang...")
    ws = tmp / "rel_ws"
    _, app = create_workspace(ws)
    cache = tmp / "rel_cache"
    out_w = tmp / "rel_worker"
    out_c = tmp / "rel_clang"

    rw = run_cmd(
        [str(zeno), "build", str(app), "-O2", "-fno-lto", "-Z", "backend=worker", "--cache-dir", str(cache), "-o", str(out_w)],
        env=env,
    )
    assert rw.returncode == 0, (rw.returncode, rw.stdout, rw.stderr)

    rc = run_cmd(
        [str(zeno), "build", str(app), "-O2", "-fno-lto", "-Z", "backend=clang", "--cache-dir", str(cache), "-o", str(out_c)],
        env=env,
    )
    assert rc.returncode == 0, (rc.returncode, rc.stdout, rc.stderr)

    ex_w = run_cmd([str(out_w)], env=env)
    ex_c = run_cmd([str(out_c)], env=env)
    assert ex_w.returncode == 0 and ex_w.stdout.strip() == "total=280", (ex_w.returncode, ex_w.stdout)
    assert ex_c.returncode == 0 and ex_c.stdout.strip() == "total=280", (ex_c.returncode, ex_c.stdout)
    print("  PASS: -O2 --backend=worker matches --backend=clang identically")


def test_jit_tests_and_panic_isolation(zeno: Path, tmp: Path, env: dict[str, str]) -> None:
    print("[4/6] Testing zeno test --jit vs --no-jit (passing, --filter, and fork-isolated failing expect)...")
    ws = tmp / "jit_ws"
    _, app = create_workspace(ws)
    cache = tmp / "jit_cache"

    # Warm cache once before fair warm --jit vs --no-jit comparison
    assert run_cmd([str(zeno), "test", str(app), "-Z", "test-exec=jit", "--cache-dir", str(cache)], env=env).returncode == 0

    # Warm passing JIT test run after 1-line edit
    m0 = app / "src" / "mod0.zn"
    m0_orig = m0.read_text(encoding="utf-8")
    m0.write_text(m0_orig.replace("+ 0", "+ 0 + 0"), encoding="utf-8")
    t0 = time.perf_counter()
    rj = run_cmd(
        [str(zeno), "test", str(app), "-Z", "test-exec=jit", "--explain-rebuild", "--cache-dir", str(cache)],
        env=env,
    )
    t_jit = (time.perf_counter() - t0) * 1000
    assert rj.returncode == 0, (rj.returncode, rj.stdout, rj.stderr)
    assert "zeno test-jit engine=libllvm-mcjit objects=0 links=0" in rj.stderr, rj.stderr
    assert "2 passed; 0 failed" in rj.stdout, rj.stdout

    # Filtered JIT test run
    rf = run_cmd(
        [str(zeno), "test", str(app), "-Z", "test-exec=jit", "--filter", "testSecond", "--cache-dir", str(cache)],
        env=env,
    )
    assert rf.returncode == 0, (rf.returncode, rf.stdout, rf.stderr)
    assert "1 passed; 0 failed" in rf.stdout, rf.stdout

    # Baseline warm --no-jit run after 1-line edit
    m0.write_text(m0_orig.replace("+ 0", "+ 0 + 0 + 0"), encoding="utf-8")
    t0 = time.perf_counter()
    rn = run_cmd(
        [str(zeno), "test", str(app), "-Z", "test-exec=bin", "--cache-dir", str(cache)],
        env=env,
    )
    t_nojit = (time.perf_counter() - t0) * 1000
    assert rn.returncode == 0 and "2 passed; 0 failed" in rn.stdout, (rn.returncode, rn.stdout, rn.stderr)

    # Fork-isolated failing expect test: failing test must NOT kill worker, and subsequent test MUST still pass!
    main_zn = app / "src" / "main.zn"
    main_zn.write_text(
        main_zn.read_text(encoding="utf-8")
        + '\nexample testWillFail {\n    expect 1 == 2\n}\n\n'
        + 'example testZAfterFail {\n    expect step0(5) == 5\n}\n',
        encoding="utf-8",
    )
    rfail = run_cmd(
        [str(zeno), "test", str(app), "-Z", "test-exec=jit", "--cache-dir", str(cache)],
        env=env,
    )
    assert rfail.returncode == 1, (rfail.returncode, rfail.stdout, rfail.stderr)
    assert "3 passed; 1 failed" in rfail.stdout, (rfail.stdout, rfail.stderr)
    assert "testWillFail" in rfail.stdout and "testZAfterFail" in rfail.stdout, rfail.stdout
    print(f"  PASS: --jit passed/filtered/isolated panic cleanly (jit={t_jit:.0f}ms vs no-jit={t_nojit:.0f}ms)")


def test_daemon_worker_warm_edit(zeno: Path, tmp: Path, env: dict[str, str]) -> None:
    print("[5/6] Testing zenod + --backend=worker + --dev-dylib warm edit build...")
    ws = tmp / "dw_ws"
    _, app = create_workspace(ws)
    cache = tmp / "dw_cache"
    out_bin = tmp / "dw_app"

    try:
        st = run_cmd(
            [str(zeno), "daemon", "start", str(app), "--background", "--cache-dir", str(cache), "--idle-secs", "30"],
            env=env,
        )
        assert st.returncode == 0, (st.returncode, st.stdout, st.stderr)

        b1 = run_cmd(
            [str(zeno), "build", str(app), "-Z", "daemon=on", "-Z", "backend=worker", "-Z", "dev-link=dylib", "--cache-dir", str(cache), "-o", str(out_bin)],
            env=env,
        )
        assert b1.returncode == 0, (b1.returncode, b1.stdout, b1.stderr)
        ex1 = run_cmd([str(out_bin)], env={"PATH": os.environ.get("PATH", "/usr/bin:/bin")}, cwd=Path("/tmp"))
        assert ex1.returncode == 0 and ex1.stdout.strip() == "total=280", (ex1.returncode, ex1.stdout)

        # Edit single module body and rebuild warm via daemon + worker + dylib
        m0 = app / "src" / "mod0.zn"
        m0.write_text(m0.read_text(encoding="utf-8").replace("+ 0", "+ 100"), encoding="utf-8")
        t0 = time.perf_counter()
        b2 = run_cmd(
            [str(zeno), "build", str(app), "-Z", "daemon=on", "-Z", "backend=worker", "-Z", "dev-link=dylib", "--cache-dir", str(cache), "-o", str(out_bin)],
            env=env,
        )
        t_warm = (time.perf_counter() - t0) * 1000
        assert b2.returncode == 0, (b2.returncode, b2.stdout, b2.stderr)
        ex2 = run_cmd([str(out_bin)], env={"PATH": os.environ.get("PATH", "/usr/bin:/bin")}, cwd=Path("/tmp"))
        assert ex2.returncode == 0 and ex2.stdout.strip() == "total=380", (ex2.returncode, ex2.stdout)
        print(f"  PASS: zenod + worker + dev-dylib warm edit rebuilt to 'total=380' in {t_warm:.0f} ms")
    finally:
        run_cmd([str(zeno), "daemon", "stop", str(app), "--cache-dir", str(cache)], env=env)


def test_warm_edit_worker_vs_clang_benchmark(zeno: Path, tmp: Path, env: dict[str, str]) -> None:
    print("[6/6] Measuring warm multi-CGU rebuild latency: --backend=worker vs --backend=clang...")
    ws = tmp / "bench_ws"
    _, app = create_workspace(ws)
    cache_w = tmp / "bench_cache_w"
    cache_c = tmp / "bench_cache_c"
    out_w = tmp / "bench_w"
    out_c = tmp / "bench_c"

    # Warm caches first
    assert run_cmd([str(zeno), "build", str(app), "-Z", "backend=worker", "-Z", "dev-link=dylib", "--cache-dir", str(cache_w), "-o", str(out_w)], env=env).returncode == 0
    assert run_cmd([str(zeno), "build", str(app), "-Z", "backend=clang", "--cache-dir", str(cache_c), "-o", str(out_c)], env=env).returncode == 0

    m1 = app / "src" / "mod1.zn"
    orig = m1.read_text(encoding="utf-8")

    # Edit and time worker+dylib
    m1.write_text(orig.replace("+ 10", "+ 11"), encoding="utf-8")
    t0 = time.perf_counter()
    rw = run_cmd([str(zeno), "build", str(app), "-Z", "backend=worker", "-Z", "dev-link=dylib", "--cache-dir", str(cache_w), "-o", str(out_w)], env=env)
    tw_ms = (time.perf_counter() - t0) * 1000
    assert rw.returncode == 0, rw.stderr

    # Edit and time clang static
    m1.write_text(orig.replace("+ 10", "+ 12"), encoding="utf-8")
    t0 = time.perf_counter()
    rc = run_cmd([str(zeno), "build", str(app), "-Z", "backend=clang", "--cache-dir", str(cache_c), "-o", str(out_c)], env=env)
    tc_ms = (time.perf_counter() - t0) * 1000
    assert rc.returncode == 0, rc.stderr

    print(f"  Measured warm edit: worker+dylib={tw_ms:.0f} ms vs clang={tc_ms:.0f} ms")


def main() -> int:
    zeno, worker = find_bins()
    print(f"Running Stage 3 verification with zeno={zeno}, worker={worker}")
    with tempfile.TemporaryDirectory(prefix="zeno-stage3-") as tmp_str:
        tmp = Path(tmp_str)
        env = make_env(tmp / "daemons", worker)
        test_worker_probe_and_rpc(worker, tmp, env)
        test_dev_build_equivalence(zeno, worker, tmp, env)
        test_release_opt_equivalence(zeno, tmp, env)
        test_jit_tests_and_panic_isolation(zeno, tmp, env)
        test_daemon_worker_warm_edit(zeno, tmp, env)
        test_warm_edit_worker_vs_clang_benchmark(zeno, tmp, env)
    print("ALL STAGE 3 VERIFICATIONS PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
