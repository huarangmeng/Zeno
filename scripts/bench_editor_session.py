"""Measure first, continuous and restarted editor requests on saved source edits."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import time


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
    args = parser.parse_args()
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
                            rows.append(dict(method=method, iteration=i, wall_ns=elapsed, rss_kib=rss,
                                             phase="restart" if restarted else "edit" if i else "first"))
                    finally:
                        proc.stdin.close()
                        proc.wait(timeout=10)
            src.write_text(original)
    args.output.write_text(json.dumps(rows, indent=2) + "\n")


if __name__ == "__main__":
    main()
