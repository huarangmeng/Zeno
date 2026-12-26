"""Measure first, continuous and restarted editor requests on saved source edits."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time


def darwin_footprint(pid):
    report = subprocess.check_output(["vmmap", "-summary", str(pid)], text=True)
    fields = {}
    for label, key in (("", "footprint_bytes"), (" (peak)", "peak_footprint_bytes")):
        match = re.search(r"^Physical footprint" + re.escape(label) +
                          r":\s*([\d.]+)([BKMG]?)\s*$", report, re.MULTILINE)
        if not match:
            raise ValueError("vmmap did not report physical footprint")
        fields[key] = round(float(match[1]) * 1024 ** {"": 0, "B": 0, "K": 1,
                                                       "M": 2, "G": 3}[match[2]])
    return fields


def request(proc, version, method):
    payload = dict(version=version, method=method)
    if method == "context":
        payload["function"] = "main"
    proc.stdin.write(json.dumps(payload) + "\n")
    proc.stdin.flush()
    for line in proc.stdout:
        row = json.loads(line)
        if row.get("event") == "done":
            if row.get("status") != 0 or row.get("version") != version:
                raise RuntimeError(row)
            return
    raise RuntimeError(f"session exited before {version}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path, required=True)
    parser.add_argument("--project", type=Path, default=Path(__file__).resolve().parents[1] / "compiler")
    parser.add_argument("--runs", type=int, default=30)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--darwin-footprint", action="store_true",
                        help="also sample vmmap on first/last edit and restart (separate diagnostic run)")
    args = parser.parse_args()
    if args.darwin_footprint and sys.platform != "darwin":
        parser.error("--darwin-footprint requires macOS")
    if not 1 <= args.runs <= 510:
        parser.error("--runs must be between 1 and 510")
    exe = args.compiler.resolve(strict=True)
    rows = []
    with tempfile.TemporaryDirectory(prefix="editor-requests-") as tmp:
        root = Path(tmp)
        project = root / "compiler"
        shutil.copytree(args.project, project, ignore=shutil.ignore_patterns("out", "build"))
        src = project / "src/main.zn"
        original = src.read_text()
        marker = "unknown option '"
        if original.count(marker) != 1:
            raise ValueError("expected one edit site")
        for method in ("check", "context"):
            cache = root / ("cache-" + method)
            for restarted in (False, True):
                start = time.perf_counter_ns()
                with subprocess.Popen([exe, "editor-session", project, "--jobs", "8", "--cache-dir", cache],
                                      stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as proc:
                    try:
                        for i in range(1 if restarted else args.runs + 1):
                            if i:
                                src.write_text(original.replace(marker, f"unknown option {i:06d} '"))
                                start = time.perf_counter_ns()
                            request(proc, i + 1, method)
                            elapsed = time.perf_counter_ns() - start
                            rss = int(subprocess.check_output(["ps", "-o", "rss=", "-p", str(proc.pid)]))
                            row = dict(method=method, iteration=i, wall_ns=elapsed, rss_kib=rss,
                                       phase="restart" if restarted else "edit" if i else "first",
                                       malloc_space_efficient=os.getenv("MallocSpaceEfficient"))
                            if args.darwin_footprint and i in (0, args.runs):
                                row.update(darwin_footprint(proc.pid))
                            rows.append(row)
                    finally:
                        proc.stdin.close()
                        proc.wait(timeout=10)
            src.write_text(original)
    args.output.write_text(json.dumps(rows, indent=2) + "\n")


if __name__ == "__main__":
    main()
