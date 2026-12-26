"""macOS regression: parallel snapshot reads release host handles between checks."""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path, required=True)
    exe = parser.parse_args().compiler.resolve(strict=True)
    if sys.platform != "darwin":
        parser.error("requires the macOS leaks utility")
    with tempfile.TemporaryDirectory() as tmp:
        project = Path(tmp) / "project"
        src = project / "src"
        src.mkdir(parents=True)
        (project / "Zeno.toml").write_text('[package]\nname = "demo"\nversion = "0.1.0"\nkind = "application"\n')
        # The snapshot switches to parallel reads at 64 paths.
        for i in range(70):
            (src / f"aux{i}.zn").write_text(f"pub fun value() -> I32 {{ return {i} }}\n")
        with subprocess.Popen([exe, "editor-session", project, "--cache-dir", Path(tmp) / "cache", "--jobs", "8"],
                              env=dict(os.environ, MallocStackLogging="1"), text=True,
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE) as child:
            try:
                for version in range(1, 6):
                    (src / "main.zn").write_text(f"pub fun main() -> I32 {{ return {version} }}\n")
                    child.stdin.write(json.dumps(dict(version=version, method="check")) + "\n")
                    child.stdin.flush()
                    line = child.stdout.readline()
                    if not line or json.loads(line) != dict(event="done", version=version, status=0):
                        raise RuntimeError(f"unexpected check response: {line!r}")
                result = subprocess.run(["leaks", "-quiet", str(child.pid)], capture_output=True, text=True, timeout=60)
                if result.returncode or not re.search(r": 0 leaks for 0 total leaked bytes\.", result.stdout):
                    raise RuntimeError((result.stdout + result.stderr)[:4000])
            finally:
                child.stdin.close()
                child.wait(timeout=10)
    print("PASS: five parallel checks, no leaked allocations")


if __name__ == "__main__":
    main()
