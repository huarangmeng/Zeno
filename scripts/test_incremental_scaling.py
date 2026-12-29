#!/usr/bin/env python3
"""S7-S12 Incremental Scaling & Workload Verification Harness.

Generates deterministic, real-syntax Zeno projects at configurable scale
(default ~10,000 lines; supports --lines 100000 for 100K scale) and asserts:
  - S7.2: 3-tier object retention budget (0, partial, full) -> verified_object_reused_bytes > 0
          and object_bytes_reread == 0 under full budget with identical program output.
  - S7.3: Counter self-check (cold full build records full work; warm private edit drops cleanly).
  - S8:   Zero deep cloning of untouched resident query shards (`query_rows_cloned == 0`,
          `resident_query_hits > 0`, `query_hot_rows_decoded == 0` in daemon mode).
  - S9:   Equal-length private edit rechecks only 1 function (`functions_checked == 1`),
          with `effect_solver_nodes <= 1`, `effect_solver_sccs == 0`, `reverse_edges_rebuilt == 0`.
  - S10:  Fixed-grouping private edit replans/rehashes only 1 dirty CGU
          (`units_replanned == 1`, `unit_hashes_recomputed == 1`, `objects_compiled == 1`,
          `package_objects_compiled == 0`), and running the rebuilt binary prints the new literal.
"""

from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def run_cmd(cmd: list[str], env: dict[str, str], check: bool = True) -> tuple[subprocess.CompletedProcess[str], float]:
    t0 = time.perf_counter()
    p = subprocess.run(cmd, env=env, text=True, capture_output=True)
    dt_ms = (time.perf_counter() - t0) * 1000.0
    if check and p.returncode != 0:
        raise RuntimeError(
            f"command failed ({p.returncode}): {' '.join(cmd)}\n"
            f"stdout:\n{p.stdout}\nstderr:\n{p.stderr}"
        )
    return p, dt_ms


def generate_scaling_project(root: Path, target_lines: int) -> tuple[Path, Path]:
    """Generates a realistic multi-module project with one active target module
    plus N unrelated modules totaling ~target_lines lines of valid Zeno code."""
    proj = root / "scaleApp"
    src = proj / "src"
    src.mkdir(parents=True, exist_ok=True)
    (proj / "Zeno.toml").write_text(
        '[package]\nname = "scaleApp"\nversion = "0.1.0"\nkind = "application"\n\n'
        '[dependencies]\ncore = "builtin"\nalloc = "builtin"\nstd = "builtin"\n',
        encoding="utf-8",
    )

    # Each unrelated module has ~250 lines (50 real functions * 5 lines each).
    lines_per_mod = 250
    mod_count = max(12, target_lines // lines_per_mod)
    fns_per_mod = 50
    for m in range(mod_count):
        body = [f"pub copy struct Mod{m}State {{ pub a: I32, pub b: I32 }}\n"]
        for f in range(fns_per_mod):
            body.append(
                f"pub fun m{m}_f{f}(x: I32) -> I32 {{\n"
                f"    let s = Mod{m}State {{ a: x +% {f + 1}, b: x +% {m + 3} }}\n"
                f"    let y = s.a +% s.b\n"
                f"    return y ^ {(f * 7 + m) & 255}\n"
                f"}}\n"
            )
        (src / f"mod{m}.zn").write_text("\n".join(body), encoding="utf-8")

    # Active target module with one private helper whose literal we mutate.
    active = src / "active.zn"
    active.write_text(
        "fun secretBanner() -> Text {\n"
        '    return "BANNER_0001"\n'
        "}\n\n"
        "pub fun renderBanner() -> Text {\n"
        "    return secretBanner()\n"
        "}\n",
        encoding="utf-8",
    )

    # Consumer calling active + one function from each unrelated module so all modules are reachable.
    main_lines = ["use std.io.println", "use scaleApp.active.renderBanner"]
    for m in range(mod_count):
        main_lines.append(f"use scaleApp.mod{m}.m{m}_f0")
    main_lines.append("\npub fun main() {\n    var acc: I32 = 0")
    for m in range(mod_count):
        main_lines.append(f"    acc +%= m{m}_f0({m})")
    main_lines.append('    let b = renderBanner()\n    println("{b}:{acc}")\n}\n')
    (src / "main.zn").write_text("\n".join(main_lines), encoding="utf-8")
    return proj, active


def verify_scaling(zeno: Path, daemon_bin: Path | None, target_lines: int) -> None:
    with tempfile.TemporaryDirectory(prefix="zeno-scale-") as raw:
        tmp = Path(raw)
        proj, active = generate_scaling_project(tmp, target_lines)
        cache = tmp / "cache"
        out_bin = tmp / "scale_out"
        daemon_dir = tmp / "daemon_run"
        daemon_dir.mkdir()
        env = dict(os.environ)
        env["ZENO_DAEMON_DIR"] = str(daemon_dir)
        env["ZENO_CACHE_DIR"] = str(cache)
        if daemon_bin is not None and daemon_bin.is_file():
            env["ZENO_DAEMON_BIN"] = str(daemon_bin)
            env["ZENO_BACKEND_WORKER"] = str(daemon_bin)
        else:
            env["ZENO_NO_DAEMON"] = "1"

        try:
            # 1. Cold full build (S7.3 counter self-check: cold must check many functions & replan all units)
            cold_stats_path = tmp / "cold_stats.json"
            cold_env = dict(env, ZENO_STATS_JSON=str(cold_stats_path))
            _, dt_cold = run_cmd([str(zeno), "build", str(proj), "-o", str(out_bin), "--cache-dir", str(cache)], cold_env)
            cold_stats = json.loads(cold_stats_path.read_text(encoding="utf-8"))
            r0, _ = run_cmd([str(out_bin)], env)
            assert r0.stdout.strip().startswith("BANNER_0001:"), r0.stdout
            assert cold_stats["functions_checked"] > 100, cold_stats
            assert cold_stats["units_replanned"] > 1, cold_stats
            assert cold_stats["unit_hashes_recomputed"] == cold_stats["units_replanned"], cold_stats

            # 2. Warmup private edit #1 (populates L2 ResidentQueryPool & ResidentUnitPlanView in daemon)
            active.write_text(active.read_text(encoding="utf-8").replace("BANNER_0001", "BANNER_0002"), encoding="utf-8")
            warm1_stats_path = tmp / "warm1_stats.json"
            run_cmd(
                [str(zeno), "build", str(proj), "-o", str(out_bin), "--cache-dir", str(cache)],
                dict(env, ZENO_STATS_JSON=str(warm1_stats_path)),
            )
            r1, _ = run_cmd([str(out_bin)], env)
            assert r1.stdout.strip().startswith("BANNER_0002:"), r1.stdout

            # 3. Measured resident warm private edit #2 (S8 + S9 + S10 + S7.2 full budget!)
            active.write_text(active.read_text(encoding="utf-8").replace("BANNER_0002", "BANNER_0003"), encoding="utf-8")
            warm2_stats_path = tmp / "warm2_stats.json"
            _, dt_warm = run_cmd(
                [str(zeno), "build", str(proj), "-o", str(out_bin), "--cache-dir", str(cache)],
                dict(env, ZENO_STATS_JSON=str(warm2_stats_path)),
            )
            w2 = json.loads(warm2_stats_path.read_text(encoding="utf-8"))
            r2, _ = run_cmd([str(out_bin)], env)
            assert r2.stdout.strip().startswith("BANNER_0003:"), r2.stdout

            # S9 assertions: only 1 function rechecked, zero SCC/reverse-edge rebuild on unrelated modules!
            assert w2["functions_checked"] == 1, w2
            assert w2["effect_solver_nodes"] <= 1, w2
            assert w2["effect_solver_sccs"] == 0, w2
            assert w2["reverse_edges_rebuilt"] == 0, w2
            # S10 assertions: only 1 root unit compiled, 0 upstream package objects compiled!
            assert w2["objects_compiled"] == 1, w2
            assert w2["package_objects_compiled"] == 0, w2
            assert w2["units_replanned"] == 1, w2
            # S7.2 full-budget object reuse assertion: verified clean objects reused with 0 reread!
            assert w2["verified_object_reused_bytes"] > 0, w2
            assert w2["object_bytes_reread"] == 0, w2
            if daemon_bin is not None and daemon_bin.is_file():
                # S8 + S10 resident L2 assertions: 0 deep-cloned hot rows, 0 decoded hot rows, only 1 unit rehashed!
                assert w2["query_rows_cloned"] == 0, w2
                assert w2["resident_query_hits"] > 0, w2
                assert w2["query_hot_rows_decoded"] == 0, w2
                assert w2["unit_hashes_recomputed"] == 1, w2

            # 4. S7.2 budget=0 control: verifies object_bytes_reread > 0 and verified_object_reused_bytes == 0!
            active.write_text(active.read_text(encoding="utf-8").replace("BANNER_0003", "BANNER_0004"), encoding="utf-8")
            zero_stats_path = tmp / "zero_budget_stats.json"
            run_cmd(
                [str(zeno), "build", str(proj), "-o", str(out_bin), "--cache-dir", str(cache)],
                dict(env, ZENO_STATS_JSON=str(zero_stats_path), ZENO_OBJECT_RETAIN_BUDGET_BYTES="0"),
            )
            z0 = json.loads(zero_stats_path.read_text(encoding="utf-8"))
            r3, _ = run_cmd([str(out_bin)], env)
            assert r3.stdout.strip().startswith("BANNER_0004:"), r3.stdout
            assert z0["verified_object_reused_bytes"] == 0 and z0["object_bytes_reread"] > 0, z0

            # 5. S7.2 partial budget control (8 KiB -> fits only a subset of clean objects, never overflows!)
            active.write_text(active.read_text(encoding="utf-8").replace("BANNER_0004", "BANNER_0005"), encoding="utf-8")
            part_stats_path = tmp / "part_budget_stats.json"
            run_cmd(
                [str(zeno), "build", str(proj), "-o", str(out_bin), "--cache-dir", str(cache)],
                dict(env, ZENO_STATS_JSON=str(part_stats_path), ZENO_OBJECT_RETAIN_BUDGET_BYTES="8192"),
            )
            zp = json.loads(part_stats_path.read_text(encoding="utf-8"))
            r4, _ = run_cmd([str(out_bin)], env)
            assert r4.stdout.strip().startswith("BANNER_0005:"), r4.stdout
            assert zp["verified_object_reused_bytes"] <= 8192, zp

            print(
                f"PASS: scaling (~{target_lines} lines): cold={dt_cold:.0f}ms warm={dt_warm:.0f}ms "
                f"checked={w2['functions_checked']} sccs={w2['effect_solver_sccs']} "
                f"cloned={w2['query_rows_cloned']} units_rehashed={w2['unit_hashes_recomputed']} "
                f"obj_reused={w2['verified_object_reused_bytes']}B reread={w2['object_bytes_reread']}B"
            )
        finally:
            if daemon_bin is not None and daemon_bin.is_file():
                run_cmd([str(zeno), "daemon", "stop"], env, check=False)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--compiler", type=Path, default=ROOT / "out/debug/zeno")
    ap.add_argument("--daemon", type=Path, default=ROOT / "out/debug/zeno-daemon")
    ap.add_argument("--lines", type=int, default=10000)
    args = ap.parse_args()
    zeno = args.compiler.resolve()
    daemon = args.daemon.resolve() if args.daemon and args.daemon.exists() else None
    verify_scaling(zeno, daemon, args.lines)
    return 0


if __name__ == "__main__":
    sys.exit(main())
