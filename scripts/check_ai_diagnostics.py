"""Reproduce the M1 diagnostic calibration with the offline compiler."""
import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import subprocess


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", required=True, type=Path)
    parser.add_argument("--jobs", default=4, type=int)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    compiler = args.compiler.resolve()

    def check(path):
        bad = path.parent.name == "compile-fail"
        p = subprocess.run([compiler, "check", path, "--diagnostic-format", "json"],
                           cwd=root, capture_output=True, text=True, timeout=120)
        if p.returncode != int(bad):
            raise RuntimeError((path, p.returncode, p.stdout, p.stderr))
        errors = [d for d in map(json.loads, p.stdout.splitlines()) if d["severity"] == "error"]
        if bool(errors) != bad:
            raise ValueError((path, errors))
        return path, errors

    cases = [p for kind in ("compile-fail", "compile-pass")
             for p in sorted((root / "tests/spec" / kind).glob("*.zn"))]
    with ThreadPoolExecutor(args.jobs) as pool:
        results = dict(pool.map(check, cases))
    counts = Counter(code for ds in results.values() for code in {d["code"] for d in ds})
    ranked = sorted(counts, key=lambda code: (-counts[code], code))[:15]
    for path, ds in results.items():
        for d in ds:
            if d["code"] not in ranked:
                continue
            suggestions = d["suggestions"]
            assert suggestions, (path, d)
            for action in suggestions:
                assert action["applicability"] == "needs_review" and action["edits"] == [], (path, d)
                assert action["action"] and action["reason"] == d["message"], (path, d)
                assert action["evidence"] == [d["primarySpan"], *(v["span"] for v in d["labels"])], (path, d)
                if "borrowed parameter" in d["message"]:
                    assert "borrowed" in action["action"] and "caller" in action["action"], (path, d)
    print(json.dumps({"failingInputs": sum(bool(ds) for ds in results.values()),
                      "passingControls": sum(not ds for ds in results.values()),
                      "errorsByInputs": {k: counts[k] for k in ranked}}, indent=2))


if __name__ == "__main__":
    main()
