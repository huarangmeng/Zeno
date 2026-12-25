"""Calibrate fixed patches against ordinary tests, semantic context and preview.

These are tool ablations on the same candidate, not independent agent trials.
The independent oracle runs in a separate copy after the three observations.
"""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def tasks():
    # Take the implementation from the repo; fail calibration if its shape changes.
    source = (ROOT / "compiler/src/session/run.zn").read_text()
    start = source.index("pub fun parseUsizeDigits(")
    parser = source[start:source.index("\n}", start) + 2]
    old = "let trimmed = text.trim()"
    assert parser.count(old) == 1
    extended = parser.replace(old, "let input = text.trim()\n    let trimmed = if input.startsWith(\"+\") { input.dropFirst(1) } else { input }")
    public = 'example compatibility { expect parseUsizeDigits("42") == Some(42) }'
    oracle = ('example independent {\n    expect parseUsizeDigits("+37") == Some(37)\n'
              '    expect parseUsizeDigits(" 42 ") == Some(42)\n'
              '    expect parseUsizeDigits("+") == None\n    expect parseUsizeDigits("ab") == None\n}')
    bad = extended.replace("var acc:", 'if trimmed == "42" { return Some(0) }\n    var acc:')
    yield ("compiler-plus", "parseUsizeDigits", parser, public, extended, bad,
           public.replace("Some(42)", "Some(0)"), oracle)
    parser = "pub fun firstWord(data: Bytes) -> Option<U16> { return data.tryReadU16Le(0) }"
    public = "example compatibility { expect firstWord([1, 2].view()) == Some(513) }"
    extended = parser + "\npub fun networkWord(data: Bytes) -> Option<U16> { return data.tryReadU16Be(0) }"
    oracle = ("example independent {\n    expect networkWord([0, 9].view()) == Some(9)\n"
              "    expect firstWord([0, 9].view()) == Some(2304)\n"
              "    expect networkWord([0].view()) == None\n    expect firstWord([0].view()) == None\n}")
    yield ("core-byte-order", "firstWord", parser, public, extended,
           extended.replace("tryReadU16Le", "tryReadU16Be"), public.replace("513", "258"), oracle)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--compiler", type=Path, required=True)
    args = p.parse_args()
    exe = args.compiler.resolve()
    rows = []
    with tempfile.TemporaryDirectory(prefix="zeno-m1-") as tmp:
        work = Path(tmp)
        env = dict(os.environ, ZENO_CACHE_DIR=str(work / "cache"))

        def run(*cmd, codes=(0,)):
            proc = subprocess.run([exe, *cmd], cwd=work, env=env, capture_output=True,
                                  text=True, timeout=180)
            if proc.returncode not in codes:
                raise RuntimeError((cmd, proc.returncode, proc.stdout[-2000:], proc.stderr[-2000:]))
            return proc

        def package(path, fn, test):
            (path / "src").mkdir(parents=True)
            shutil.copyfile(ROOT / "tests/spec/patch-preview/endianExtension/Zeno.toml", path / "Zeno.toml")
            (path / "src/subject.zn").write_text(fn + "\n\n" + test + "\n")

        for name, symbol, original, test, good, bad, weakened, oracle in tasks():
            base = work / name / "base"
            package(base, original, test)
            run("test", base)
            for wrong in (False, True):
                candidate = base.parent / ("wrong" if wrong else "reference")
                package(candidate, bad if wrong else good, weakened if wrong else test)
                ordinary = run("test", candidate)
                context = json.loads(run("context", candidate, "--function", symbol, "--json").stdout)
                assert context["queryStatus"] == "ok" and context["behavior"], context
                review = json.loads(run("preview", candidate, "--against", base, "--run-affected",
                                        "--json", codes=(int(wrong),)).stdout)
                assert review["checks"]["candidate"]["ok"] and review["behavior"]["ok"] != wrong, review
                grade = candidate.with_name(candidate.name + "-grade")
                shutil.copytree(candidate, grade, ignore=shutil.ignore_patterns("build", "out"))
                with (grade / "src/subject.zn").open("a") as f:
                    f.write("\n" + oracle + "\n")
                independent = run("test", grade, "--filter", "independent", codes=(int(wrong),))
                rows.append(dict(task=name, candidate=candidate.name, A_test=ordinary.returncode,
                                 B_context=context["queryStatus"], C_preview=review["status"],
                                 independent=independent.returncode))
        # Additional controls cover all seven M1 task families. These are
        # paired evidence checks; they are not more independent agent trials.
        controls = {}
        alloc = ROOT / "lib/zeno/alloc"
        result = json.loads(run("context", alloc, "--function", "Vec.tryPush", "--json").stdout)
        assert result["expected"] == "Result<Unit, (AllocError, T)>"
        assert any("incoming" in str(b).lower() for b in result["behavior"])
        controls["container"] = run("test", alloc, "--filter", "vecTryPushReturns").returncode
        for name, bad, good, code in (
            ("ownership", "moveBorrowedParameter", "borrowReplacement", "E0501"),
            ("no_alloc", "noAllocTransitive", "closureBlockResult", "E0305"),
        ):
            failed = run("check", ROOT / f"tests/spec/compile-fail/{bad}.zn",
                         "--diagnostic-format", "json", codes=(1,))
            ds = [json.loads(line) for line in failed.stdout.splitlines()]
            assert any(d["code"] == code and d["suggestions"] for d in ds), ds
            run("check", ROOT / f"tests/spec/compile-pass/{good}.zn")
            controls[name] = code
        migration = work / "migration"
        shutil.copytree(ROOT / "tests/spec/context-query/dependencyDiscovery", migration)
        lib = migration / "library/src/api.zn"
        client = migration / "app/src/main.zn"
        lib.write_text(lib.read_text().replace("nextValue", "readValue"))
        run("check", migration / "app", codes=(1,))
        discovery = json.loads(run("search", migration / "app", "readValue", "--deps").stdout)
        assert any(v.get("receiverImportPath") == "kit.api.Reader" for v in discovery["items"])
        client.write_text(client.read_text().replace("reader.nextValue", "reader.readValue"))
        run("check", migration / "app")
        controls["cross_package_rename"] = discovery["coverage"]["status"]
        hole = ROOT / "tests/spec/context-query/holeWord"
        draft = work / "no-endian-requirement.zn"
        source = (hole / "src/protocol.zn").read_text()
        draft.write_text(source.replace("    expect firstWord([1, 2].view()) == Some(513)\n", ""))
        ambiguous = json.loads(run("context", hole, "--hole", "word", "--overlay",
                                   f"{hole}/src/protocol.zn={draft}", "--json").stdout)
        assert {"data.readU16Le(0)", "data.readU16Be(0)"} <= set(ambiguous["candidates"])
        assert "Some(513)" not in str(ambiguous["behavior"])
        controls["underspecified_order"] = "both candidates retained"
    print(json.dumps({"patchComparisons": rows, "additionalControls": controls}, indent=2))


if __name__ == "__main__":
    main()
