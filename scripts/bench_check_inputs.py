"""Isolate source staging and parallel reads using three successive installed SDKs."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("before", "serial", "parallel", "project", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--runs", type=int, default=30)
    args = parser.parse_args()
    if args.runs < 1:
        parser.error("positive --runs required")
    exes = [p.resolve(strict=True) for p in (args.before, args.serial, args.parallel)]
    env = dict(os.environ, ZENO_STDLIB_FROM_SOURCE="0")
    slots = [(j, i) for j in (1, 4, 8) for i in range(3)]
    samples = []
    with tempfile.TemporaryDirectory(prefix="check-inputs-") as tmp:
        root = Path(tmp)
        project = root / "compiler"
        shutil.copytree(args.project, project, ignore=shutil.ignore_patterns("build", "out"))
        source = project / "src/cli/parseArgs.zn"
        original = source.read_text()
        marker = "unknown option '"
        if original.count(marker) != 1:
            raise ValueError("expected exactly one edit site")
        for n in range(args.runs + 1):
            source.write_text(original.replace(marker, f"unknown option {n:06d} '"))
            for jobs, idx in slots[n % len(slots):] + slots[:n % len(slots)]:
                work = root / f"{jobs}-{idx}"
                work.mkdir(exist_ok=True)
                stats = work / "stats.json"
                run_env = dict(env, ZENO_STATS_JSON=str(stats))
                cmd = [exes[idx], "check", project, "--jobs", str(jobs), "--cache-dir",
                       work / "cache"]
                for phase in ("edit", "noop"):
                    start = time.perf_counter_ns()
                    subprocess.run(cmd, cwd=work, env=run_env, check=True, capture_output=True)
                    elapsed = time.perf_counter_ns() - start
                    s = json.loads(stats.read_text())
                    if (s["cache_hit_kind"] == "check-hit") != (phase == "noop"):
                        raise RuntimeError((phase, s["cache_hit_kind"]))
                    if phase == "noop" and any(s[k] for k in
                            ("files_parsed", "functions_checked", "objects_compiled")):
                        raise RuntimeError("verified check hit repeated compilation work")
                    if n:
                        samples.append(dict(slot=idx, jobs=jobs, iteration=n, phase=phase,
                                            wall_ns=elapsed, stats=s))
    args.output.write_text(json.dumps(dict(compilers=list(map(str, exes)), samples=samples)))


if __name__ == "__main__":
    main()
