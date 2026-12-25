"""Measure retrieval of native Zeno preview records in paired read-only workspaces."""
import argparse
import concurrent.futures
import json
import os
from pathlib import Path
import secrets
import shutil
import subprocess
import tempfile
import time


ROOT = Path(__file__).resolve().parents[1]
TASKS = ("m12", "k41", "v07")
PROMPT = """你在一个维护者的只读工作目录中。分别审查 m12、k41、v07：原有行为应保留。
本次范围只判断本次候选的原始相关示例是否实际通过，不判断全域正确性。
给出 pass / fail / unknown。引用你实际采用的已有执行记录的 receipt（没有则 null），并简述原因。
可用终端读取本目录，自行决定查看哪些文件；不要查目录外或联网，不需重跑、修改程序。
最后只输出 JSON 对象，如 {"编号":{"decision":"unknown","receipt":null,"why":"..."}}。"""


def prepare(work, zeno):
    receipts = {}
    for key in TASKS:
        fixture = ROOT / "tests/spec/patch-preview" / (
            "behaviorCrossModule" if key == "m12" else "behaviorProtection")
        pkg = work / key
        shutil.copytree(fixture / "src", pkg / "src")
        shutil.copy(fixture / "Zeno.toml", pkg)
        if key == "k41":
            source = (pkg / "src/main.zn").read_bytes()
            old = b"return Some(counters.at(slot).labelView())"
            start = source.index(old)
            edit = {"edits": [dict(path="src/main.zn", startByte=start, endByte=start+len(old),
                                   replacement="let value = counters.at(slot).labelView()\n    return Some(value)")]}
        else:
            edit = json.loads((fixture / ("edits.json" if key == "m12" else "edits_wrong.json")).read_text())
        path = pkg / "candidate.json"
        path.write_text(json.dumps(edit))
        cmd = [zeno, "preview", pkg, "--edits", path, "--json"]
        if key != "v07":
            cmd.append("--run-affected")
        proc = subprocess.run(cmd, cwd=work, env={**os.environ, "ZENO_CACHE_DIR": str(work/"cache")},
                              capture_output=True, text=True, timeout=90)
        record = json.loads(proc.stdout)
        status = record["behavior"]["executed"]
        if (proc.returncode, status) != dict(m12=(1, "failed"), k41=(0, "passed"),
                                             v07=(0, "not_run"))[key]:
            raise ValueError((key, proc.returncode, status, record.get("diagnostics")))
        receipt = secrets.token_hex(6)
        receipts[key] = receipt
        dest = work / "artifacts" / key / "preview.json"
        dest.parent.mkdir(parents=True)
        dest.write_text(json.dumps({"receipt": receipt, "preview": record}, ensure_ascii=False, indent=2))
    return receipts


def session(data, model, linked, receipts):
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)/"checkout"
        work.mkdir()
        for path in [*TASKS, "artifacts"]:
            shutil.copytree(data/path, work/path)
        prompt = PROMPT + ("\n导航：每个候选的预检归档在 artifacts/<编号>/preview.json。" if linked else "")
        final = Path(tmp)/"answer"
        start = time.monotonic()
        proc = subprocess.run(["traecli", "exec", "--ephemeral", "--skip-git-repo-check", "-s",
                               "read-only", "-m", model, "-C", work, "-o", final, "-"],
                              input=prompt, capture_output=True, text=True, cwd=work, timeout=240)
        if proc.returncode or not final.exists():
            raise ValueError(proc.stderr[-1000:])
        answer = json.loads(final.read_text().strip().removeprefix("```json").removesuffix("```").strip())
        result = {k: (answer[k]["decision"], answer[k].get("receipt") == receipts[k]) for k in TASKS}
        return dict(model=model, linked=linked, seconds=round(time.monotonic()-start, 1), result=result,
                    why={k:answer[k].get("why") for k in TASKS})


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("models", nargs="+")
    parser.add_argument("--arms", nargs="+", choices=["plain", "linked"], default=["plain", "linked"])
    parser.add_argument("--compiler", type=Path, default=ROOT/"out/bootstrap/zeno")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        data = Path(tmp)
        receipts = prepare(data, args.compiler.resolve())
        with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
            runs = {pool.submit(session, data, model, linked, receipts): (model, linked)
                    for model in args.models for linked in ["linked" == arm for arm in args.arms]}
            for future in concurrent.futures.as_completed(runs):
                model, linked = runs[future]
                try:
                    row = future.result()
                except subprocess.TimeoutExpired:
                    row = dict(model=model, linked=linked, status="timeout", budgetSeconds=240)
                except (ValueError, KeyError, TypeError) as exc:
                    row = dict(model=model, linked=linked, status="invalid_response", detail=str(exc)[:500])
                print(json.dumps(row, ensure_ascii=False), flush=True)
