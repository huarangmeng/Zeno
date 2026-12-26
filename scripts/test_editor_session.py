"""Compare sequential resident requests with fresh CLI processes on edited inputs."""
import argparse
import json
import subprocess
import tempfile
from pathlib import Path


def compare_requests(exe, package):
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        project = root / "project"
        project.mkdir()
        if package:
            (project / "src").mkdir()
            src = project / "src/main.zn"
            manifest = project / "Zeno.toml"
            config = '[package]\nname = "demo"\nversion = "0.1.0"\nkind = "application"\n'
            manifest.write_text(config)
        else:
            src = project / "main.zn"
        saved = "pub fun main() -> I32 { return 17 }\n"
        bad = saved.replace("17", "true")
        src.write_text(saved)
        common = [str(project if package else src), "--cache-dir"]
        # The reference CLI must never prepopulate the resident process's cache.
        with subprocess.Popen([exe, "editor-session", *common, root / "resident-cache"], cwd=root, text=True,
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE) as child:
            def request(version, method, **kwargs):
                child.stdin.write(json.dumps(dict(version=version, method=method, **kwargs)) + "\n")
                child.stdin.flush()
                rows = []
                while True:
                    line = child.stdout.readline()
                    if not line:
                        raise RuntimeError(f"session ended before response to {method} {version}")
                    row = json.loads(line)
                    if row.get("event") == "done":
                        assert row["version"] == version
                        return row["status"], rows
                    rows.append(row)

            def compare(version, method, args, **kwargs):
                result = subprocess.run([exe, method, *common, root / "cli-cache", "--json", *args],
                                        cwd=root, capture_output=True, text=True, timeout=60)
                actual = request(version, method, **kwargs)
                expected = result.returncode, [json.loads(x) for x in result.stdout.splitlines()]
                assert actual == expected, (version, method, actual, expected)

            try:
                compare(1, "check", ["--changed"])
                compare(1, "context", ["--function", "main"], function="main")
                src.write_text(bad)
                compare(2, "check", ["--changed"])
                src.write_text(saved)
                compare(3, "context", ["--function", "main"], function="main")
                status, diagnostics = request(4, "check", path=str(src), text=bad)
                assert status == 1 and diagnostics and src.read_text() == saved
                status, rows = request(3, "check")
                assert (status, rows) == (2, [])
                compare(5, "check", ["--changed"])
                src.unlink()
                compare(7, "check", ["--changed"])
                src.write_text(saved)
                compare(8, "context", ["--function", "main"], function="main")
                if package:
                    manifest.write_text(config + '[target]\nprofile = "invalid-profile"\n')
                    compare(9, "check", ["--changed"])
                    assert request(9, "check")[0] != 0
                    manifest.write_text(config)
                    compare(10, "context", ["--function", "main"], function="main")
            finally:
                child.stdin.close()
                child.wait(timeout=10)
        assert child.returncode == 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", required=True, type=Path)
    exe = parser.parse_args().compiler.resolve(strict=True)
    for package in (False, True):
        compare_requests(exe, package)
    print("PASS: isolated resident/CLI diagnostics and queries, overlays, versions and config recovery")


if __name__ == "__main__":
    main()
