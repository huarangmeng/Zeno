#!/usr/bin/env python3
"""Measure reproducible CLI performance baselines for the Zeno compiler.

Only the Python standard library is used. Every scenario keeps input and output
paths fixed, warms up before sampling and records the compiler's own stage
timings from stderr. Write a baseline with --output and compare against it with
--baseline (a regression fails when the median or p95 grows past the budget).
"""
from __future__ import annotations

import argparse
import json
import math
import os
from pathlib import Path
import platform
import statistics
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
STAGE_PREFIX = "zeno timing "


def p95(samples):
    ordered = sorted(samples)
    index = max(0, math.ceil(0.95 * len(ordered)) - 1)
    return ordered[index]


def summarize(samples: list[float]) -> dict:
    return {
        "count": len(samples),
        "median_ms": round(statistics.median(samples), 3),
        "p95_ms": round(p95(samples), 3),
        "max_ms": round(max(samples), 3),
    }


def parse_timings(stderr: str) -> dict[str, int]:
    stages: dict[str, int] = {}
    for line in stderr.splitlines():
        if not line.startswith(STAGE_PREFIX):
            continue
        body = line[len(STAGE_PREFIX):]
        if " ns=" not in body:
            continue
        name, value = body.split(" ns=", 1)
        try:
            stages[name.strip()] = int(value.strip())
        except ValueError:
            continue
    return stages


def run_command(args: list[str], env: dict[str, str], cwd: Path) -> tuple[float, str, str]:
    start = time.perf_counter_ns()
    proc = subprocess.run(args, cwd=cwd, env=env, capture_output=True, text=True, timeout=300)
    elapsed_ms = (time.perf_counter_ns() - start) / 1_000_000
    if proc.returncode != 0:
        raise RuntimeError((args, proc.returncode, proc.stdout[-2000:], proc.stderr[-2000:]))
    return elapsed_ms, proc.stdout, proc.stderr


def measure_scenario(name: str, command, samples: int, warmup: int, env: dict[str, str],
                     cwd: Path) -> dict:
    for _ in range(warmup):
        run_command(command(), env, cwd)
    durations: list[float] = []
    stage_samples: dict[str, list[int]] = {}
    for _ in range(samples):
        duration, _stdout, stderr = run_command(command(), env, cwd)
        durations.append(duration)
        for stage, nanos in parse_timings(stderr).items():
            stage_samples.setdefault(stage, []).append(nanos)
    result = summarize(durations)
    result["stages_ns"] = {
        stage: {
            "median": int(statistics.median(values)),
            "max": max(values),
        }
        for stage, values in sorted(stage_samples.items())
    }
    return result


def hello_scenarios(zeno: Path, root: Path, cache: Path, samples: int, warmup: int,
                    env: dict[str, str]) -> dict:
    hello = root / "hello.zn"
    dest = root / "hello.bin"
    build = [str(zeno), "build", str(hello), "--cache-dir", str(cache),
             "--timings", "--explain-rebuild", "--clang", env.get("ZENO_LLVM_CLANG", "clang"),
             "-o", str(dest)]
    hello.write_text('use std.io\nfun main() { io.println("baseline") }\n')
    check = [str(zeno), "check", str(hello), "--cache-dir", str(cache),
             "--timings", "--format", "json"]

    # Warm the content-addressed build receipt, then measure identical-input reuse.
    run_command(build, env, ROOT)
    reuse = measure_scenario(
        "hello-build-reuse", lambda: build, samples, warmup, env, ROOT)

    toggle = [True]

    def rebuild_command():
        toggle[0] = not toggle[0]
        hello.write_text(
            'use std.io\nfun main() { io.println("'
            + ("baseline-a" if toggle[0] else "baseline-b") + '" ) }\n')
        return build

    rebuild = measure_scenario(
        "hello-build-rebuild", rebuild_command, samples, 0, env, ROOT)

    run_command(check, env, ROOT)
    check_result = measure_scenario(
        "hello-check", lambda: check, samples, warmup, env, ROOT)
    return {
        "hello-check": check_result,
        "hello-build-reuse": reuse,
        "hello-build-rebuild": rebuild,
    }


def compiler_scenarios(zeno: Path, cache: Path, samples: int, warmup: int,
                       env: dict[str, str]) -> dict:
    check = [str(zeno), "check", "compiler", "--cache-dir", str(cache),
             "--timings", "--format", "json"]
    return {
        "compiler-check": measure_scenario(
            "compiler-check", lambda: check, samples, warmup, env, ROOT),
    }


def compare_baseline(current: dict, baseline: dict, regression_percent: float) -> list[str]:
    failures: list[str] = []
    baseline_scenarios = baseline.get("scenarios", {})
    limit = 1.0 + regression_percent / 100.0
    for name, result in current["scenarios"].items():
        previous = baseline_scenarios.get(name)
        if not previous:
            continue
        for metric in ("median_ms", "p95_ms", "max_ms"):
            old = previous.get(metric)
            new = result.get(metric)
            if old is None or new is None or old <= 0:
                continue
            ratio = new / old
            if ratio > limit:
                failures.append(
                    f"{name}.{metric}: {new:.1f}ms vs baseline {old:.1f}ms "
                    f"({ratio:.2f}x > {limit:.2f}x)")
    return failures


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--compiler", type=Path, default=ROOT / "out/bootstrap/zeno")
    parser.add_argument("--samples", type=int, default=10)
    parser.add_argument("--warmup", type=int, default=1)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--baseline", type=Path)
    parser.add_argument("--regression-percent", type=float, default=20.0)
    parser.add_argument("--include-compiler", action="store_true")
    args = parser.parse_args()
    if args.samples < 1:
        parser.error("--samples must be at least 1")
    zeno = args.compiler.resolve()
    if not os.access(zeno, os.X_OK):
        parser.error(f"compiler is not executable: {zeno}")
    (ROOT / "out").mkdir(exist_ok=True)
    env = dict(os.environ)
    if "ZENO_LLVM_CLANG" not in env and not os.environ.get("ZENO_LLVM_CLANG"):
        for candidate in (
            "/opt/homebrew/opt/llvm@23/bin/clang",
            "/usr/local/opt/llvm@23/bin/clang",
        ):
            if Path(candidate).is_file():
                env["ZENO_LLVM_CLANG"] = candidate
                break
    with tempfile.TemporaryDirectory(prefix="zeno-perf-", dir=ROOT / "out") as temp:
        root = Path(temp)
        cache = root / "cache"
        cache.mkdir()
        scenarios = hello_scenarios(
            zeno, root, cache, args.samples, args.warmup, env)
        if args.include_compiler:
            scenarios.update(compiler_scenarios(
                zeno, cache, args.samples, max(1, args.warmup), env))
    document = {
        "schemaVersion": 1,
        "compiler": str(zeno),
        "platform": {
            "system": platform.system(),
            "machine": platform.machine(),
            "python": platform.python_version(),
        },
        "samples": args.samples,
        "scenarios": scenarios,
    }
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(document, indent=2, sort_keys=True) + "\n")
    for name, result in scenarios.items():
        print(f"{name}: median={result['median_ms']}ms "
              f"p95={result['p95_ms']}ms max={result['max_ms']}ms")
    if args.baseline:
        baseline = json.loads(args.baseline.read_text())
        failures = compare_baseline(document, baseline, args.regression_percent)
        if failures:
            for line in failures:
                print("FAIL: " + line, file=sys.stderr)
            return 1
        print("PASS: performance within baseline budget")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
