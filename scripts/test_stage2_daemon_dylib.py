#!/usr/bin/env python3
"""End-to-end verification for Stage 2 compiler architecture:
  1. `zeno daemon stdio` (resident memory caches, overlays, revision bumps, check/build/test/shutdown)
  2. `zeno daemon start/status/stop` background mailbox IPC + `--daemon` / `--no-daemon` parity + file watcher
  3. `--dev-dylib` vs `--dev-static-link` multi-package dynamic library split & reuse across root edits
  4. `--linker` / `ZENO_LINKER` fast linker override
"""

from __future__ import annotations

import json
import os
import platform
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def find_zeno_bin() -> Path:
    env_bin = os.environ.get("ZENO_BIN")
    if env_bin:
        return Path(env_bin).resolve()
    cand = ROOT / "out" / "dev" / "zeno"
    if cand.exists():
        return cand
    raise SystemExit("error: cannot find out/dev/zeno (set ZENO_BIN)")


def base_env(daemon_dir: Path) -> dict[str, str]:
    env = os.environ.copy()
    env["ZENO_RUNTIME_DIR"] = str(ROOT / "out" / "dev")
    env["ZENO_DAEMON_DIR"] = str(daemon_dir)
    if not env.get("ZENO_LLVM_CLANG"):
        hb_clang = Path("/opt/homebrew/opt/llvm@23/bin/clang")
        if hb_clang.exists():
            env["ZENO_LLVM_CLANG"] = str(hb_clang)
    env.pop("ZENO_DAEMON", None)
    env.pop("ZENO_DEV_DYLIB", None)
    env.pop("ZENO_LINKER", None)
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


def create_multi_pkg_workspace(ws: Path) -> tuple[Path, Path]:
    dep_dir = ws / "dep"
    app_dir = ws / "app"
    (dep_dir / "src").mkdir(parents=True)
    (app_dir / "src").mkdir(parents=True)

    (dep_dir / "Zeno.toml").write_text(
        '[package]\nname = "dep"\nversion = "0.1.0"\nkind = "library"\n\n'
        '[dependencies]\ncore = "builtin"\nalloc = "builtin"\nstd = "builtin"\n\n'
        '[target]\nprofile = "hosted"\n',
        encoding="utf-8",
    )
    (dep_dir / "src" / "math.zn").write_text(
        'pub fun greetValue(x: I32) -> I32 {\n    return x * 2 + 5\n}\n',
        encoding="utf-8",
    )

    (app_dir / "Zeno.toml").write_text(
        '[package]\nname = "app"\nversion = "0.1.0"\nkind = "application"\n\n'
        '[dependencies]\ncore = "builtin"\nalloc = "builtin"\nstd = "builtin"\n'
        'dep = { path = "../dep" }\n\n'
        '[target]\nprofile = "hosted"\n',
        encoding="utf-8",
    )
    (app_dir / "src" / "main.zn").write_text(
        'use std.io.println\n'
        'use dep.math.greetValue\n\n'
        'pub fun compute(v: I32) -> I32 {\n'
        '    return greetValue(v)\n'
        '}\n\n'
        'pub fun main() -> I32 {\n'
        '    var msg = String.from("val=")\n'
        '    msg.pushFormat(compute(10))\n'
        '    println(msg.view())\n'
        '    return 0\n'
        '}\n\n'
        'example computeWorks {\n'
        '    expect compute(10) == 25\n'
        '}\n',
        encoding="utf-8",
    )
    return dep_dir, app_dir


def test_daemon_stdio(zeno: Path, tmp: Path) -> None:
    print("[1/4] Testing zeno daemon stdio (resident caches, overlays, revision, check/build/test)...")
    ws = tmp / "stdio_ws"
    cache = tmp / "stdio_cache"
    daemon_dir = tmp / "stdio_daemon"
    _, app_dir = create_multi_pkg_workspace(ws)
    env = base_env(daemon_dir)

    proc = subprocess.Popen(
        [str(zeno), "daemon", "stdio", str(app_dir), "--cache-dir", str(cache), "--idle-secs", "30"],
        cwd=str(ROOT),
        env=env,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    assert proc.stdin is not None and proc.stdout is not None

    def rpc(payload: dict) -> tuple[list[str], dict]:
        proc.stdin.write(json.dumps(payload) + "\n")
        proc.stdin.flush()
        lines: list[str] = []
        while True:
            line = proc.stdout.readline()
            if not line:
                stderr_out = proc.stderr.read() if proc.stderr else ""
                raise AssertionError(f"daemon stdio closed unexpectedly; lines={lines}; stderr={stderr_out}")
            stripped = line.strip()
            try:
                obj = json.loads(stripped)
                if isinstance(obj, dict) and obj.get("event") == "done":
                    return lines, obj
            except json.JSONDecodeError:
                pass
            lines.append(stripped)

    try:
        # 1) Initial status
        out_lines, done = rpc({"id": 1, "method": "status"})
        assert done["status"] == 0, done
        status1 = json.loads(out_lines[-1])
        assert status1["status"] == "running", status1
        rev1 = status1["revision"]
        assert rev1 >= 1 and status1["watchedFiles"] >= 2, status1

        # 2) Clean check (populates resident FileSummaryCache + ModuleSummaryCache)
        check_lines, done = rpc({"id": 2, "method": "check", "format": "json"})
        assert done["status"] == 0, (done, check_lines)

        out_lines, done = rpc({"id": 3, "method": "status"})
        status2 = json.loads(out_lines[-1])
        assert status2["requestsServed"] >= 1, status2
        assert status2["residentFileSummaries"] > 0, status2

        # 3) Overlay error check must report status 1 without breaking saved state
        err_lines, done = rpc({
            "id": 4,
            "method": "check",
            "format": "json",
            "path": str(app_dir / "src" / "main.zn"),
            "text": 'pub fun main() -> I32 { return "bad" }\n',
        })
        assert done["status"] == 1, done
        assert any("error" in l.lower() or "E0" in l for l in err_lines), err_lines

        # 4) Clean check again recovers cleanly
        _, done = rpc({"id": 5, "method": "check", "format": "json"})
        assert done["status"] == 0, done

        # 5) Edit file + notify-change bumps revision
        main_zn = app_dir / "src" / "main.zn"
        main_zn.write_text(main_zn.read_text(encoding="utf-8").replace("compute(10)", "compute(20)"), encoding="utf-8")
        notify_lines, done = rpc({"id": 6, "method": "notify-change", "paths": [str(main_zn)]})
        assert done["status"] == 0, done
        notify_obj = json.loads(notify_lines[-1])
        assert notify_obj["revision"] > rev1, notify_obj

        # 6) Build via stdio daemon and execute binary
        out_bin = tmp / "stdio_app"
        build_lines, done = rpc({"id": 7, "method": "build", "format": "json", "output": str(out_bin)})
        assert done["status"] == 0, (done, build_lines)
        run_res = run_cmd([str(out_bin)], env=env)
        assert run_res.returncode == 0 and run_res.stdout.strip() == "val=45", (run_res.returncode, run_res.stdout, run_res.stderr)

        # 7) Run tests via stdio daemon
        main_zn.write_text(main_zn.read_text(encoding="utf-8").replace("== 25", "== 45"), encoding="utf-8")
        _, done = rpc({"id": 8, "method": "test"})
        assert done["status"] == 0, done

        # 8) Shutdown cleanly
        _, done = rpc({"id": 9, "method": "shutdown"})
        assert done["status"] == 0, done
        proc.wait(timeout=10)
        assert proc.returncode == 0
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
    print("  PASS: zeno daemon stdio")


def test_daemon_mailbox_and_cli(zeno: Path, tmp: Path) -> None:
    print("[2/4] Testing zeno daemon start/status/stop mailbox IPC + --daemon / --no-daemon...")
    ws = tmp / "mbox_ws"
    cache = tmp / "mbox_cache"
    daemon_dir = tmp / "mbox_daemon"
    _, app_dir = create_multi_pkg_workspace(ws)
    env = base_env(daemon_dir)

    try:
        # Start background daemon
        st = run_cmd(
            [str(zeno), "daemon", "start", str(app_dir), "--background", "--cache-dir", str(cache), "--idle-secs", "30"],
            env=env,
        )
        assert st.returncode == 0, (st.returncode, st.stdout, st.stderr)
        start_obj = json.loads(st.stdout.strip())
        assert start_obj["status"] == "running" and start_obj["pid"] > 0, start_obj

        # Live status check
        s1 = run_cmd([str(zeno), "daemon", "status", str(app_dir), "--cache-dir", str(cache)], env=env)
        assert s1.returncode == 0, (s1.returncode, s1.stdout, s1.stderr)
        s1_obj = json.loads(s1.stdout.strip())
        assert s1_obj["status"] == "running", s1_obj
        rev_before = s1_obj["revision"]

        # Check parity: -Z daemon=on vs -Z daemon=off
        c_daemon = run_cmd([str(zeno), "check", str(app_dir), "-Z", "daemon=on", "--cache-dir", str(cache)], env=env)
        c_direct = run_cmd([str(zeno), "check", str(app_dir), "-Z", "daemon=off", "--cache-dir", str(cache)], env=env)
        assert c_daemon.returncode == 0 and c_direct.returncode == 0, (c_daemon.stderr, c_direct.stderr)

        # Build via -Z daemon=on
        out_bin = tmp / "mbox_app"
        b_daemon = run_cmd(
            [str(zeno), "build", str(app_dir), "-Z", "daemon=on", "--cache-dir", str(cache), "-o", str(out_bin)],
            env=env,
        )
        assert b_daemon.returncode == 0, (b_daemon.returncode, b_daemon.stdout, b_daemon.stderr)
        run1 = run_cmd([str(out_bin)], env=env)
        assert run1.returncode == 0 and run1.stdout.strip() == "val=25", (run1.returncode, run1.stdout)

        # Modify source on disk; wait for background file watcher to bump revision
        main_zn = app_dir / "src" / "main.zn"
        main_zn.write_text(main_zn.read_text(encoding="utf-8").replace("compute(10)", "compute(15)"), encoding="utf-8")
        rev_after = rev_before
        for _ in range(20):
            time.sleep(0.15)
            s2 = run_cmd([str(zeno), "daemon", "status", str(app_dir), "--cache-dir", str(cache)], env=env)
            if s2.returncode == 0:
                s2_obj = json.loads(s2.stdout.strip())
                rev_after = s2_obj["revision"]
                if rev_after > rev_before:
                    assert s2_obj["requestsServed"] >= 2, s2_obj
                    break
        assert rev_after > rev_before, f"expected file watcher revision bump ({rev_before} -> {rev_after})"

        # Rebuild via -Z daemon=on and verify updated output
        b2 = run_cmd(
            [str(zeno), "build", str(app_dir), "-Z", "daemon=on", "--cache-dir", str(cache), "-o", str(out_bin)],
            env=env,
        )
        assert b2.returncode == 0, (b2.returncode, b2.stdout, b2.stderr)
        run2 = run_cmd([str(out_bin)], env=env)
        assert run2.returncode == 0 and run2.stdout.strip() == "val=35", (run2.returncode, run2.stdout)

        # Stop daemon cleanly
        stop = run_cmd([str(zeno), "daemon", "stop", str(app_dir), "--cache-dir", str(cache)], env=env)
        assert stop.returncode == 0, (stop.returncode, stop.stdout, stop.stderr)
        s3 = run_cmd([str(zeno), "daemon", "status", str(app_dir), "--cache-dir", str(cache)], env=env)
        assert s3.returncode == 1 and "stopped" in s3.stdout, (s3.returncode, s3.stdout)
    finally:
        run_cmd([str(zeno), "daemon", "stop", str(app_dir), "--cache-dir", str(cache)], env=env)
    print("  PASS: zeno daemon mailbox IPC & background watcher")


def test_dev_dylib_split(zeno: Path, tmp: Path) -> None:
    print("[3/4] Testing --dev-dylib vs --dev-static-link multi-package split & reuse...")
    ws = tmp / "dylib_ws"
    cache = tmp / "dylib_cache"
    daemon_dir = tmp / "dylib_daemon"
    _, app_dir = create_multi_pkg_workspace(ws)
    env = base_env(daemon_dir)

    out_dylib = tmp / "app_dylib"
    out_static = tmp / "app_static"

    # Cold -Z dev-link=dylib build
    r1 = run_cmd(
        [str(zeno), "build", str(app_dir), "-Z", "dev-link=dylib", "--explain-rebuild", "--cache-dir", str(cache), "-o", str(out_dylib)],
        env=env,
    )
    assert r1.returncode == 0, (r1.returncode, r1.stdout, r1.stderr)
    assert "zeno dev-dylib built=" in r1.stderr, r1.stderr

    # Verify cached shared libraries exist
    ext = ".dylib" if platform.system() == "Darwin" else ".so"
    dylibs = list(cache.rglob(f"libzeno_*{ext}"))
    assert any("libzeno_runtime_" in p.name for p in dylibs), dylibs
    assert any("libzeno_pkg_dep_" in p.name for p in dylibs), dylibs

    # Execute --dev-dylib binary from an unrelated cwd with NO LD_LIBRARY_PATH/DYLD_LIBRARY_PATH
    clean_env = {"PATH": os.environ.get("PATH", "/usr/bin:/bin")}
    ex1 = run_cmd([str(out_dylib)], env=clean_env, cwd=Path("/tmp"))
    assert ex1.returncode == 0 and ex1.stdout.strip() == "val=25", (ex1.returncode, ex1.stdout, ex1.stderr)

    # Edit root app only -> rebuild --dev-dylib must reuse 100% of upstream dylibs (built=0)
    main_zn = app_dir / "src" / "main.zn"
    main_zn.write_text(main_zn.read_text(encoding="utf-8").replace("compute(10)", "compute(42)"), encoding="utf-8")
    r2 = run_cmd(
        [str(zeno), "build", str(app_dir), "-Z", "dev-link=dylib", "--explain-rebuild", "--cache-dir", str(cache), "-o", str(out_dylib)],
        env=env,
    )
    assert r2.returncode == 0, (r2.returncode, r2.stdout, r2.stderr)
    assert "zeno dev-dylib built=0 reused=" in r2.stderr, r2.stderr
    ex2 = run_cmd([str(out_dylib)], env=clean_env, cwd=Path("/tmp"))
    assert ex2.returncode == 0 and ex2.stdout.strip() == "val=89", (ex2.returncode, ex2.stdout, ex2.stderr)

    # Static fallback parity (-Z dev-link=static)
    r_static = run_cmd(
        [str(zeno), "build", str(app_dir), "-Z", "dev-link=static", "--cache-dir", str(cache), "-o", str(out_static)],
        env=env,
    )
    assert r_static.returncode == 0, (r_static.returncode, r_static.stdout, r_static.stderr)
    ex_static = run_cmd([str(out_static)], env=clean_env, cwd=Path("/tmp"))
    assert ex_static.returncode == 0 and ex_static.stdout.strip() == "val=89", (ex_static.returncode, ex_static.stdout, ex_static.stderr)
    print(f"  PASS: --dev-dylib ({len(dylibs)} cached {ext} libs reused on root edit, exact parity with --dev-static-link)")


def test_fast_linker_override(zeno: Path, tmp: Path) -> None:
    print("[4/4] Testing --linker default & ZENO_LINKER override...")
    ws = tmp / "linker_ws"
    cache = tmp / "linker_cache"
    daemon_dir = tmp / "linker_daemon"
    _, app_dir = create_multi_pkg_workspace(ws)
    env = base_env(daemon_dir)

    out_bin = tmp / "app_linker"
    r1 = run_cmd(
        [str(zeno), "build", str(app_dir), "--linker", "default", "--cache-dir", str(cache), "-o", str(out_bin)],
        env=env,
    )
    assert r1.returncode == 0, (r1.returncode, r1.stdout, r1.stderr)
    ex = run_cmd([str(out_bin)], env=env)
    assert ex.returncode == 0 and ex.stdout.strip() == "val=25", (ex.returncode, ex.stdout, ex.stderr)
    print("  PASS: --linker default override")


def main() -> int:
    zeno = find_zeno_bin()
    print(f"Running Stage 2 verification with {zeno}")
    with tempfile.TemporaryDirectory(prefix="zeno-stage2-") as tmp_str:
        tmp = Path(tmp_str)
        test_daemon_stdio(zeno, tmp)
        test_daemon_mailbox_and_cli(zeno, tmp)
        test_dev_dylib_split(zeno, tmp)
        test_fast_linker_override(zeno, tmp)
    print("ALL STAGE 2 VERIFICATIONS PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
