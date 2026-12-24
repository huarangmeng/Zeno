"""Replay controlled Zeno candidate comparisons. Runs only the fixtures below."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
MANIFEST = ROOT / "tests/spec/context-query/customSearch/Zeno.toml"

# Visible, discriminating, then evaluation-only inputs. Fix all expectations
# independently of candidate ranking. Do not expose evaluation inputs to context.
CASES = {
    "lower": (
        "a: I32, b: I32", "I32",
        {"higher": "if self.a > self.b { return Answer { v: self.a } }\nreturn Answer { v: self.b }",
         "lower": "if self.a < self.b { return Answer { v: self.a } }\nreturn Answer { v: self.b }",
         "left": "return Answer { v: self.a }"},
        [("a: 3, b: 3", "3"), ("a: 1, b: 4", "1"), ("a: 7, b: -2", "-2")]),
    "suffix": (
        "s: Text, q: Text", "Bool",
        {"prefix": "return Answer { v: self.s.startsWith(self.q) }",
         "suffix": "return Answer { v: self.s.endsWith(self.q) }",
         "whole": "return Answer { v: self.s == self.q }"},
        [('s: "ab", q: "ab"', "true"), ('s: "ba", q: "a"', "true"),
         ('s: "ab", q: "a"', "false")]),
}


def run(compiler, work, *args):
    return subprocess.run([compiler, *map(str, args)], cwd=work, capture_output=True,
                          text=True, timeout=90, env={**os.environ, "ZENO_CACHE_DIR": str(work / "cache")})


def probe(compiler, name, case, work):
    fields, kind, methods, inputs = case
    pkg = work / "probe"
    (pkg / "src").mkdir(parents=True)
    (pkg / "Zeno.toml").write_bytes(MANIFEST.read_bytes())
    src = pkg / "src/main.zn"
    body = "\n".join(f"fun {k}(self) -> Answer {{ {v} }}" for k, v in methods.items())
    decl = "view struct" if kind == "Bool" else "struct"
    base = (f"{decl} Source {{ {fields.replace(', ', chr(10))} }}\nstruct Answer {{ v: {kind} }}\n"
            f"impl Source {{\n{body}\n}}\nfun pick(source: Source) -> {kind} {{\n"
            "let result: Answer = hole(choice)\nreturn result.v\n}\n")
    stages = ["visible", "contrast", "holdout"]
    examples = [f"example {stage} {{\n expect pick(Source {{ {args} }}) == {want}\n}}\n"
                for stage, (args, want) in zip(stages, inputs)]
    src.write_text(base + examples[0])
    q = run(compiler, work, "context", pkg, "--hole", "choice", "--max-candidates", "8", "--json")
    if q.returncode:
        raise ValueError(q.stdout + q.stderr)
    result = json.loads(q.stdout)
    order = result["candidates"]
    expected = {f"source.{m}()" for m in methods}
    if set(order) != expected:
        raise ValueError(f"{name}: expected {expected}, got {order}; {result.get('diagnostics')}")
    rows = {}
    for idx, expr in enumerate(order):
        src.write_text(base.replace("hole(choice)", expr) + "".join(examples))
        report = work / f"report{idx}.json"
        proc = run(compiler, work, "test", pkg, "--report-json", report)
        if not report.exists():
            raise ValueError(proc.stdout + proc.stderr)
        tests = json.loads(report.read_text())["tests"]
        row = {}
        for test in tests:
            key = test["name"].split(".")[-1]
            if test["status"] == "failed" and test["failure"]["kind"] != "assertion":
                raise ValueError(test)
            row[key] = test["status"]
        if set(row) != set(stages) or any(v not in {"passed", "failed"} for v in row.values()):
            raise ValueError(tests)
        rows[expr] = row
    return {"task": name, "ranking": order, "evidence": rows}


def units(compiler, work):
    pkg = work / "units"
    (pkg / "src").mkdir(parents=True)
    (pkg / "Zeno.toml").write_bytes(MANIFEST.read_bytes())
    src = pkg / "src/main.zn"
    rows = {}
    for wrapped in (False, True):
        types = "struct ByteOffset { n: I32 }\nstruct CharOffset { n: I32 }\n" if wrapped else ""
        signature = "byte: ByteOffset, char: CharOffset" if wrapped else "byte: I32, char: I32"
        ret = "byte.n" if wrapped else "byte"
        for swap in (False, True):
            call = "char, byte" if swap else "byte, char"
            src.write_text(types + f"fun take({signature}) -> I32 {{ return {ret} }}\n"
                           + f"fun useOffsets({signature}) -> I32 {{ return take({call}) }}\n")
            proc = run(compiler, work, "check", pkg)
            if proc.returncode != int(wrapped and swap) or (proc.returncode and "error[" not in proc.stdout + proc.stderr):
                raise ValueError(proc.stdout + proc.stderr)
            rows[f"wrapped={wrapped}, swapped={swap}"] = (proc.stdout + proc.stderr).strip() or "accepted"
    return rows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path, default=ROOT / "out/bootstrap/zeno")
    compiler = parser.parse_args().compiler.resolve()
    print("compiler sha256:", hashlib.sha256(compiler.read_bytes()).hexdigest(), flush=True)
    for name, case in CASES.items():
        with tempfile.TemporaryDirectory() as tmp:
            print(json.dumps(probe(compiler, name, case, Path(tmp)), indent=2), flush=True)
    with tempfile.TemporaryDirectory() as tmp:
        print(json.dumps(units(compiler, Path(tmp)), indent=2))


if __name__ == "__main__":
    main()
