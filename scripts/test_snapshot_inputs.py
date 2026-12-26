"""Check source staging, inventory revalidation, and hits with unchanged mtimes."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path, required=True)
    exe = parser.parse_args().compiler.resolve(strict=True)
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        src = root / "src"
        src.mkdir()
        (root / "Zeno.toml").write_text('[package]\nname = "demo"\nversion = "0.1.0"\n'
                                         'kind = "application"\nentry = "demo.main.main"\n')
        mainfile = src / "main.zn"
        mainfile.write_text("pub fun main() -> I32 { return 42 }\n")
        stats = root / "stats.json"
        cache = root / "cache"
        cmd = [exe, "check", root, "--cache-dir", cache]
        env = dict(os.environ, ZENO_STATS_JSON=str(stats))

        def check(ok):
            r = subprocess.run(cmd, cwd=root, env=env, capture_output=True, timeout=90)
            assert (r.returncode == 0) == ok, (r.returncode, r.stderr, r.stdout)
            return json.loads(stats.read_text())

        check(True)
        hit = check(True)
        assert hit["cache_hit_kind"] == "check-hit"
        assert all(hit[k] == 0 for k in ("files_parsed", "functions_checked", "objects_compiled"))
        timestamps = mainfile.stat()
        mainfile.write_bytes(mainfile.read_bytes().replace(b"42", b"41"))
        os.utime(mainfile, ns=(timestamps.st_atime_ns, timestamps.st_mtime_ns))
        miss = check(True)
        assert miss["cache_hit_kind"] != "check-hit" and miss["staged_source_hits"] > 0
        assert check(True)["cache_hit_kind"] == "check-hit"
        # Mutate the inventory after the resolver has accepted the previous
        # source set. The next command must not use a receipt for that old run.
        mainfile.write_bytes(mainfile.read_bytes().replace(b"41", b"40"))
        other = src / "later.zn"
        previous = {p: p.read_bytes() for p in cache.rglob("*.zsnap")}
        assert previous
        with subprocess.Popen([*cmd, "--timings"], cwd=root, env=env, text=True,
                              stdout=subprocess.DEVNULL, stderr=subprocess.PIPE) as proc:
            changed = False
            for line in proc.stderr:
                if not changed and line.startswith("zeno timing resolve "):
                    other.write_bytes(b"\xff\xfe")
                    changed = True
            assert proc.wait(timeout=60) == 0 and changed
        assert previous == {p: p.read_bytes() for p in cache.rglob("*.zsnap")}
        check(False)
        other.rename(src / "renamed.zn")
        check(False)
        (src / "renamed.zn").unlink()
        check(True)
        assert check(True)["cache_hit_kind"] == "check-hit"
    print("PASS: snapshot hits, same-size edits, invalid UTF-8, rename and concurrent additions")


if __name__ == "__main__":
    main()
