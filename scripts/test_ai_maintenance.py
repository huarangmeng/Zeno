"""Exercise M2's write boundaries and formatter on disposable sources."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import errno
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time


def concurrent_edit(exe, root, app, edited, patch, api):
    # The last snapshot input is Zeno.api. Hold its first read after the
    # producer was fingerprinted, then replace the FIFO with identical bytes.
    # The only logical change between the two inventories is the source edit.
    path = app/"Zeno.api"
    os.mkfifo(path)
    with subprocess.Popen([exe, "check", app, "--fix", "-o", patch], cwd=root,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE) as child:
        try:
            deadline = time.monotonic()+60
            while True:
                try:
                    fd = os.open(path, os.O_WRONLY | os.O_NONBLOCK)
                    break
                except OSError as exc:
                    if exc.errno != errno.ENXIO or child.poll() is not None or time.monotonic() > deadline: raise
                    time.sleep(.01)
            with os.fdopen(fd, "wb") as writer:
                path.unlink()
                path.write_bytes(api)
                edited.write_bytes(edited.read_bytes()+b"// concurrent edit\n")
                writer.write(api)
            out, err = child.communicate(timeout=60)
            assert child.returncode == 1 and b"source changed during preflight" in err, (out, err)
            assert not patch.exists() and edited.read_bytes().endswith(b"// concurrent edit\n")
        finally:
            if child.poll() is None: child.kill()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path, required=True)
    exe = parser.parse_args().compiler.resolve()
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)

        def run(*args):
            return subprocess.run([exe, *args], cwd=root, capture_output=True, timeout=120)

        src, dest = root/"original.zn", root/"published.zn"
        original = b'fun value() -> USize {\n let s = ";"; let n = s.len(); return n\n}\n'
        src.write_bytes(original)
        cmd = ("check", src, "--fix")
        result = run(*cmd)
        assert result.returncode == 0, result
        edits = json.loads(result.stdout)["edits"]
        assert len(edits) == 2
        with ThreadPoolExecutor(2) as pool:
            result = list(pool.map(lambda _: run(*cmd, "-o", dest), range(2)))
        assert sorted(p.returncode for p in result) == [0, 1], result
        expected = original
        for edit in reversed(edits):
            a, b = edit["startByte"], edit["endByte"]
            assert original[a:b] == b";"
            expected = expected[:a] + edit["replacement"].encode() + expected[b:]
        assert src.read_bytes() == original and dest.read_bytes() == expected
        assert run("check", dest, "--fix").stdout == b""
        assert run(*cmd, "-o", src).returncode == 1 and src.read_bytes() == original
        dest.unlink()
        for invalid in (original.replace(b"return n", b"return absent"),
                        original + b"example protect { let x = 1; expect x == 1 }\n"):
            src.write_bytes(invalid)
            assert run(*cmd, "-o", dest).returncode == 1
            assert src.read_bytes() == invalid and not dest.exists()

        src.write_bytes('fun value() -> Text {\r\n\t/* { */\r\n return "你好}}"\r\n}\r\n'.encode())
        once = run("fmt", src)
        assert once.returncode == 0 and once.stdout == src.read_bytes().replace(b" return", b"    return"), once
        assert run("fmt", src, "--check").returncode == 1
        dest.write_bytes(once.stdout)
        assert run("fmt", dest).stdout == once.stdout and run("fmt", dest, "--check").returncode == 0
        fixture = Path(__file__).resolve().parents[1]/"tests/spec/context-query/dependencyDiscovery"
        for tree in ("base", "current"):
            shutil.copytree(fixture, root/tree)
            app = root/tree/"app"
            main_file = app/"src/main.zn"
            main_file.write_text(main_file.read_text()+'\npub fun sample() -> I32 { return nextValue(Reader {value: 7}) }\n')
            (app/"tests").mkdir()
            (app/"tests/check.zn").write_text("use client.main.sample\nexample caller { expect sample() == 7 }\n")
        upstream = root/"current/library/src/api.zn"
        upstream.write_text(upstream.read_text().replace("    pub fun nextValue", "    @NoAlloc\n    pub fun nextValue"))
        diff = run("query", "preview", app, "--against", root/"base/app", "--json")
        assert diff.returncode == 0, diff
        report = json.loads(diff.stdout)
        assert any(c["symbol"] == "upstream.api.Reader.nextValue" and c["fields"] == "effects" for c in report["apiChanges"])
        assert {c["symbol"] for c in report["affected"]} >= {"client.main.sample","client.main.nextValue"}
        assert report["workspace"]["blackBoxTests"] == [{"file":"tests/check.zn","name":"caller","status":"not_run"}]
        assert report["workspace"]["externalCallers"] == "unknown"
        other = app/"src/helper.zn"
        other.write_text("pub fun seed() -> I32 { let n = 7\n return n }\n")
        api = run("api", app, "--update")
        assert api.returncode == 0, api
        api_bytes = (app/"Zeno.api").read_bytes()
        (app/"Zeno.api").unlink()
        other.write_text("pub fun seed() -> I32 { let n = 7; return n }\n")
        main_file.write_text(main_file.read_text().replace("return reader.nextValue()", "let x = reader.nextValue(); return x"))
        patch = root/"group.json"
        before = {f:f.read_bytes() for f in (other, main_file)}
        fixed = run("check",app,"--fix","-o",patch)
        assert fixed.returncode == 0, fixed
        edits = json.loads(patch.read_bytes())["edits"]
        assert {Path(e["path"]).resolve() for e in edits} == {f.resolve() for f in before}, edits
        assert all(f.read_bytes() == content for f,content in before.items())
        # A valid source at the very same path is still a different revision.
        for f,content in before.items():
            f.write_bytes(content.replace(b";",b"\n"))
        stale = run("query", "preview", app, "--edits", patch, "--json")
        rejected = json.loads(stale.stdout)
        assert stale.returncode == 1 and rejected["status"] == "rejected" and "sourceFingerprint" in rejected["message"], stale
        for f,content in before.items(): f.write_bytes(content)
        patch.unlink()
        if hasattr(os, "mkfifo"):
            concurrent_edit(exe,root,app,other,patch,api_bytes)
        other.write_text(other.read_text().replace("return n", "return missing"))
        assert run("check",app,"--fix","-o",patch).returncode == 1 and not patch.exists()
        print("OK: grouped fixes, concurrent publication, fallback, formatter and cross-package impact")


if __name__ == "__main__":
    main()
