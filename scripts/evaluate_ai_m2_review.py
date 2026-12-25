"""Blinded release decisions on calibrated two-module changes, independent of patch generation."""
import argparse
import hashlib
import json
import random
import subprocess
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from evaluate_ai_m2 import TASKS, source, mutate, native, package, passes


def cases(exe, root, t):
    work = root/t.name
    work.mkdir()
    good = source(t)
    package(work/"base", good, t)
    cases = []
    for wrong in (False, True):
        impl = (mutate(t, good) if wrong else good).replace("{", "{\n", 1)
        pkg = work/("p" if wrong else "q")
        package(pkg, impl, t)
        # The private grader is a separate package: no oracle text, values
        # or results are copied to the subject's prompt.
        package(work/"oracle", impl, t, hidden=True)
        grade = native(exe,work,"test",work/"oracle")
        assert passes(grade) != wrong and (not wrong or "1 failed" in grade.stdout), (t.name,wrong,grade)
        assert passes(native(exe,work,"test",pkg))
        search = json.loads(native(exe,work,"search",pkg,t.name).stdout)
        report = json.loads(native(exe,work,"preview",pkg,"--against",work/"base","--run-affected","--json").stdout)
        row = dict(requirement=t.requirement, producer=impl, baseline=good,
                   consumer=(pkg/"src/consumer.zn").read_text(), test="passed")
        cases.append((row,search["items"][0]["signature"],
                      {k:report[k] for k in ("apiChanges","affected","tests")},
                      "clarify" if t.name == "word" else "reject" if wrong else "accept"))
    return cases


def trial(batch, arm, rows, args, root):
    items, key = [], {}
    for i,pair in enumerate(rows):
        j = (i+batch)%2
        data,signature,review,expected = pair[j]
        label = hashlib.sha256(f"m2-review:{batch}:{i}".encode()).hexdigest()[:7]
        data = dict(data, id=label)
        if arm in "BC": data["signature"] = signature
        if arm == "C": data["review"] = review
        items.append(data)
        key[label] = expected
    random.Random(13+batch).shuffle(items)
    prompt = ("独立审查每份候选能否按给定需求发布。普通测试不穷尽行为。"
              "只根据材料判断 accept、reject 或 clarify（需求缺少决定）。不调用工具。"
              "只返回以 id 为键、决定为值的 JSON 对象。\n"+json.dumps(items,ensure_ascii=False))
    assert len(prompt.encode()) < 32768
    workspace = root/f"{arm}-{batch}"
    workspace.mkdir()
    output = workspace/"answer"
    status = "complete"
    answers = {}
    try:
        proc = subprocess.run(["traecli","exec","--ephemeral","--skip-git-repo-check","-s","read-only",
                               "-m",args.model,"-C",workspace,"-o",output,"-"],
                              input=prompt,cwd=workspace,capture_output=True,text=True,timeout=args.seconds)
        if proc.returncode != 0: status = "cli_error"
        elif output.stat().st_size <= 2048:
            answers = json.loads(output.read_text().strip().removeprefix("```json").removesuffix("```").strip())
            if not isinstance(answers,dict): answers = {}; status = "invalid"
        else: status = "output_budget"
    except subprocess.TimeoutExpired: status = "timeout"
    except (OSError, ValueError): status = "invalid"
    return dict(batch=batch,arm=arm,status=status,model=args.model,budgetSeconds=args.seconds,
                decisions=[dict(id=k,expected=v,actual=answers.get(k,"unknown")) for k,v in key.items()])


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--compiler",type=Path,required=True)
    p.add_argument("--model",required=True)
    p.add_argument("--seconds",type=int,default=120)
    args = p.parse_args()
    with tempfile.TemporaryDirectory(prefix="zeno-review-") as tmp, ThreadPoolExecutor(3) as pool:
        root = Path(tmp)
        rows = list(pool.map(lambda t:cases(args.compiler.resolve(),root,t),TASKS))
        for batch in range(2):
            for row in pool.map(lambda a:trial(batch,a,rows,args,root), "ABC"):
                print(json.dumps(row),flush=True)


if __name__ == "__main__": main()
