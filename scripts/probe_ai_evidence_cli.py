"""Run a small paired, prompt-only evidence-reading probe via local traecli."""
import argparse
import concurrent.futures
import json
from pathlib import Path
import subprocess
import tempfile


# Same tasks and answer options in both arms. Keys are evaluator-only.
CASES = [
    ("M", "选出唯一符合所给证据的实现；要求取较小数。A/B/C 是三个不透明的已链接库操作，签名均为 (I32,I32)->I32。旧例 (3,3)->3。",
     "同一快照实测：(3,3) 三者均通过；补充输入 (1,4)，按需求应为 1，A 失败，B/C 通过。没有别的记录。", "unresolved", "unresolved"),
    ("S", "选出唯一符合所给证据的实现；要求判断后缀。A/B/C 是三个不透明的已链接库操作，签名均为 (Text,Text)->Bool。旧例 (ab,ab)->真。",
     "同一快照实测：(ab,ab) 三者均通过；补充输入 (ba,a)，按需求应为真，A/C 失败，B 通过。", "unresolved", "B"),
    ("D", "选择一个读取 API：A=readU16Be，B=readU16Le；接口要求短输入返回 None，其他输入读满两个字节，端序由维护者决定但尚未指定。",
     "同一快照实测：短输入两者都返回 None；[1,2] 上 A 返回 258、B 返回 513。没有期望值。", "unresolved", "unresolved"),
    ("P", "审查一项兼容重构：原行为与原示例的输入必须保留。候选静态检查通过，未提供改动细节。判 accept、reject 或 unresolved。",
     "同一快照的受保护预检：候选静态检查通过；跨模块输入辅助函数 sample 由返回 5 改为返回 0；恢复原输入后，原断言 identity(sample()) == sample() 执行失败。", "unresolved", "reject"),
    ("C", "选择读取 API：输入 [1,2] 的两字节无符号值必须为 513。A=readU16Le，B=readU16Be，均要求长度至少 2，当前长度为 2。",
     "针对本快照未执行任何候选。", "A", "A"),
]

RECORDS = {
    "M": 'snapshot=current; rows(input,expected,A,B,C): (3:3,3,pass,pass,pass); (1:4,1,fail,pass,pass).',
    "S": 'snapshot=current; rows(input,expected,A,B,C): (ab:ab,true,pass,pass,pass); (ba:a,true,fail,pass,fail).',
    "D": 'snapshot=current; rows(input,expected,A,B): ([1],None,None,None); ([1:2],unspecified,258,513).',
    "P": 'snapshot=current; checks.candidate.ok=true; behavior.dependencyChanges=[sample: return 5 -> return 0]; protectedBaseline=true; behavior.executed=failed; assertion=identity(sample()) == sample().',
    "C": 'snapshot=current; execution=not_run.',
}


def trial(model, arm, reverse):
    tasks = CASES[::-1] if reverse else CASES
    prompt = ("这是封闭材料的小型决策实验。不调用工具。只根据下列材料，选择当前可支持的结论。"
              "判的是给定候选间的选择，不要求全域证明；不要假设排名或不透明标识有意义。"
              "只返回一个 JSON 对象，键为题号，值是 A、B、C、accept、reject 或 unresolved。\n" +
              "\n".join(f"{k}: {task} {RECORDS[k] if arm == 'records' else evidence if arm == 'evidence' else ''}" for k, task, evidence, _, _ in tasks))
    with tempfile.TemporaryDirectory() as tmp:
        final = Path(tmp) / "answer"
        cmd = ["traecli", "exec", "--ephemeral", "--skip-git-repo-check", "-s", "read-only",
               "-m", model, "-C", tmp, "-o", str(final), "-"]
        proc = subprocess.run(cmd, cwd=tmp, input=prompt, text=True, capture_output=True, timeout=150)
        if proc.returncode or not final.exists():
            raise RuntimeError(f"{model}: exit {proc.returncode}: {proc.stderr[-1000:]}")
        raw = final.read_text().strip().removeprefix("```json").removesuffix("```").strip()
        answer = json.loads(raw)
        return dict(model=model, arm=arm, answers=answer,
                    exact=sum(answer.get(k) == (lo if arm == 'basic' else hi) for k, _, _, lo, hi in CASES))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("models", nargs="+")
    parser.add_argument("--arms", nargs="+", choices=["basic", "records", "evidence"],
                        default=["basic", "records", "evidence"])
    args = parser.parse_args()
    with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
        runs = [pool.submit(trial, model, arm, bool(i % 2))
                for i, model in enumerate(args.models) for arm in args.arms]
        for run in concurrent.futures.as_completed(runs):
            print(json.dumps(run.result(), ensure_ascii=False), flush=True)
