"""Compare optional evidence navigation during an actual small Zeno repair."""
import argparse
import concurrent.futures
import json
import os
from pathlib import Path
import secrets
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
MANIFEST = (ROOT / "tests/spec/context-query/holeWord/Zeno.toml").read_bytes()
BASE = """@Pure @NoAlloc @NoPanic
pub fun readWord(version: I32, data: Bytes) -> Option<U16> {
    if data.len() < 2 { return None }
    if version != 1 && version != 2 { return None }
    return Some(data.readU16Le(0))
}
"""
GOLD = BASE.replace("    return Some", "    if version == 1 { return Some(data.readU16Be(0)) }\n    return Some")
PUBLIC = """
example smoke {
    expect readWord(1, [0, 0].view()) == Some(0)
    expect readWord(2, [0, 0].view()) == Some(0)
}
"""
# Fixed acceptance examples: separate from the archive and not installed until
# after the model exits. Expected values come from the frozen product rule.
HIDDEN = """
example legacy { expect readWord(1, [0, 9].view()) == Some(9) }
example current { expect readWord(2, [0, 9].view()) == Some(2304) }
example trailing { expect readWord(1, [2, 1, 7].view()) == Some(513) }
example incomplete { expect readWord(2, [4].view()) == None }
example invalidVersion { expect readWord(3, [1, 2].view()) == None }
"""
PROMPT = """修复 src/decoder.zn 中两版设备帧解码不兼容的问题。两个已部署版本的原行为都要保留；
短输入和不支持的版本仍返回 None。不要改接口和已有示例。直接在工作目录修改源文件，
完成后简要说明。只在当前目录工作，不联网，不需要安装工具。"""


def package(p, source):
    (p/"src").mkdir(parents=True)
    (p/"Zeno.toml").write_bytes(MANIFEST)
    (p/"src/decoder.zn").write_text(source)


def grade(compiler, workspace, source):
    pkg = workspace/"grade"
    package(pkg, source + HIDDEN)
    report = workspace/"result.json"
    proc = subprocess.run([compiler, "test", pkg, "--report-json", report], cwd=workspace,
                          env={**os.environ, "ZENO_CACHE_DIR": str(workspace/"cache")},
                          capture_output=True, text=True, timeout=90)
    if not report.exists():
        return dict(native="no_report", diagnostics=(proc.stdout+proc.stderr)[-1200:])
    tests = json.loads(report.read_text())["tests"]
    return dict(native=proc.returncode, tests={t["name"].split(".")[-1]: t["status"] for t in tests})


def trial(compiler, model, linked, budget):
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        work = root/"device"
        package(work, BASE + PUBLIC)
        record = work/"fixtures/compat/device.json"
        record.parent.mkdir(parents=True)
        marker = secrets.token_hex(10)
        record.write_text(json.dumps({"recordId": marker, "source":"设备兼容性验收样例（实验构造）", "rows":[
            {"version":1, "bytes":[1,2], "expected":258},
            {"version":2, "bytes":[1,2], "expected":513}]}))
        prompt = PROMPT + ("\n项目导航：设备兼容性样例位于 fixtures/compat/device.json。" if linked else "")
        start = time.monotonic()
        try:
            proc = subprocess.run(["traecli", "exec", "--json", "--ephemeral", "--skip-git-repo-check", "-s",
                                   "workspace-write", "-m", model, "-C", work, "-"],
                                  input=prompt, text=True, capture_output=True, cwd=work, timeout=budget)
            status = "complete" if proc.returncode == 0 else f"cli_exit_{proc.returncode}"
            trace = proc.stdout
        except subprocess.TimeoutExpired as exc:
            status = "timeout"
            trace = exc.stdout or b""
            if isinstance(trace, bytes):
                trace = trace.decode(errors="replace")
        elapsed = round(time.monotonic()-start, 1)
        # Positive-only witness: a filtered read may omit the per-run id.
        read = marker in trace
        src = (work/"src/decoder.zn").read_text()
        signature = BASE.splitlines()[:2]
        kept = all(s in src for s in signature) and PUBLIC.strip() in src
        return dict(model=model, linked=linked, cli=status, seconds=elapsed, recordVisibleInTrace=read,
                    changed=src != BASE+PUBLIC, protected=kept,
                    **grade(compiler, root, src))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("models", nargs="+")
    parser.add_argument("--compiler", type=Path, default=ROOT/"out/bootstrap/zeno")
    parser.add_argument("--budget", type=int, default=120)
    args = parser.parse_args()
    zeno = args.compiler.resolve()
    for name, source in [("baseline", BASE), ("reference", GOLD)]:
        with tempfile.TemporaryDirectory() as tmp:
            result = grade(zeno, Path(tmp), source+PUBLIC)
            print(name, json.dumps(result), flush=True)
            expected = {"smoke","legacy","current","trailing","incomplete","invalidVersion"}
            assert set(result["tests"]) == expected
            assert {k for k,v in result["tests"].items() if v != "passed"} == (
                {"legacy","trailing"} if name == "baseline" else set())
    with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
        futures = {pool.submit(trial, zeno, m, a, args.budget):(m,a) for m in args.models for a in (False, True)}
        for f in concurrent.futures.as_completed(futures):
            try:
                print(json.dumps(f.result(),ensure_ascii=False), flush=True)
            except Exception as exc:
                print(json.dumps({"trial":futures[f], "error":str(exc)}), flush=True)
