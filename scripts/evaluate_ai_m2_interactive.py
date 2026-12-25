"""Two held-out repository tasks. A controller executes only the selected native operations.

All arms can inspect the same editable sources and submit edits; the independent
oracle and the controller are never in the model's directory. Model sessions
are stateless: the controller supplies the same bounded history protocol.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import random
import re
import shutil
import subprocess
import tempfile
import time

from evaluate_ai_m2 import ROOT, native

FILES = ("app/src/main.zn","library/src/api.zn")
PROMPTS = {
    "migration":"将 library 的 Reader.nextValue 改名为 readValue，同步调用方。保留 client 对外的 nextValue 名称及其行为。",
    "separators":"源文件从另一套语法迁入后不能编译。修复生产代码中的语句分隔，保留所有值、公开签名和示例。",
}


def prepare(root, task):
    shutil.copytree(ROOT/"tests/spec/context-query/dependencyDiscovery",root)
    if task == "separators":
        for f,old,new in [(FILES[0],"return reader.nextValue()", "let n = reader.nextValue(); return n"),
                          (FILES[1],"return 0","let n = 0; return n")]:
            p=root/f; p.write_text(p.read_text().replace(old,new))
    return {f:(root/f).read_text() for f in FILES}


def grade(exe, root, task):
    # The grader copies only the submitted production files into a fresh case.
    with tempfile.TemporaryDirectory() as tmp:
        clean=Path(tmp)/"case"
        prepare(clean,task)
        for f in FILES: shutil.copyfile(root/f,clean/f)
        method = "readValue" if task=="migration" else "nextValue"
        oracle = (f'\nexample independent {{\n    let a = Reader {{value: -4}}\n'
                  f'    let b = Reader {{value: 91}}\n    expect a.{method}() == -4\n'
                  '    expect nextValue(b) == 91\n}\n')
        with (clean/FILES[0]).open("a") as stream: stream.write(oracle)
        r=native(exe,Path(tmp),"test",clean/"app")
        return r.returncode == 0 and "1 passed" in r.stdout and (
            task!="migration" or "fun nextValue(" not in (clean/FILES[1]).read_text())


def reference(work,task):
    for f in FILES:
        p=work/f; s=p.read_text()
        if task=="separators": s=s.replace(";","\n")
        else: s=s.replace("fun nextValue(self)", "fun readValue(self)").replace("reader.nextValue()", "reader.readValue()")
        p.write_text(s)


def trial(exe,task,arm,model,root):
    work=root/"work"; texts=prepare(work,task)
    empty=root/"participant"; empty.mkdir()
    allowed=set(re.findall(r"[A-Za-z_]\w*"," ".join(texts.values())))|{"readValue"}
    operations=["read <file>","check","test","edit","submit"]
    if arm in "BC": operations+=["search <fragment>","context <function>"]
    if arm=="C": operations+=["fix <app|library>","preview"]
    header=("修复实际工作区，仅通过以下 JSON 协议操作，不调用系统工具。"
            "每轮返回一个对象，actions 是按顺序执行的数组。只允许下列操作："+str(operations)+
            '。格式 {"actions":[{"op":"read","arg":"app/src/main.zn"}]}。'
            'edit 指定 file,old,new；old 是唯一原文，替换可用原源码标识符及需求中的新名字。'
            'fix 返回并应用编译器核验的补丁。submit 结束。可在同轮提交多条操作。'
            f"最多 5 轮、总计 120 秒。目标：{PROMPTS[task]} 文件：{FILES}。read 也可用 base/ 前缀读取迁移前源码。")
    events=[]; history=[]; start=time.monotonic(); status="round_limit"; sent=received=0
    for turn in range(5):
        prompt=header+"\n"+json.dumps(history,ensure_ascii=False)
        if sent+len(prompt.encode())>32768 or received>8192: status="byte_limit"; break
        sent+=len(prompt.encode())
        remaining=120-(time.monotonic()-start)
        if remaining<=0: status="timeout"; break
        answer=empty/f"answer{turn}"
        try:
            p=subprocess.run(["traecli","exec","--ephemeral","--skip-git-repo-check","-s","read-only",
                              "-m",model,"-C",empty,"-o",answer,"-"],input=prompt,cwd=empty,
                             capture_output=True,text=True,timeout=remaining)
            if p.returncode or not answer.exists(): status="cli_error"; break
            raw=answer.read_text().strip(); received+=len(raw.encode())
            if received>8192: status="byte_limit"; break
            actions=json.loads(raw.removeprefix("```json").removesuffix("```").strip())["actions"]
            if not isinstance(actions,list) or len(actions)>12: raise ValueError("invalid actions")
            for a in actions:
                if time.monotonic()-start>=120: status="timeout"; break
                op=a["op"]; arg=a.get("arg",""); result="unsupported"
                if op=="submit": status="submitted"; break
                if op=="read" and arg in FILES: result=(work/arg).read_text()
                elif op=="read" and arg.startswith("base/") and arg[5:] in FILES: result=(root/arg).read_text()
                elif op=="edit" and a.get("file") in FILES:
                    old,new=a["old"],a["new"]; path=work/a["file"]; code=path.read_text()
                    if old and code.count(old)==1 and len(new)<400 and set(re.findall(r"[A-Za-z_]\w*",new))<=allowed:
                        path.write_text(code.replace(old,new)); result="edited"
                    else: result="rejected"
                elif op in ("check","test") or (arm in "BC" and op in ("search","context")) or (arm=="C" and op in ("fix","preview")):
                    pkg=work/"app"
                    if op=="fix" and arg not in ("app","library"): result="specify app or library"
                    else:
                        cmd={"check":["check",pkg],"test":["test",pkg],"search":["search",pkg,arg,"--deps"],
                             "context":["context",pkg,"--function",arg,"--json"],
                             "fix":["check",work/(arg if op=="fix" else "app"),"--fix"],
                             "preview":["preview",pkg,"--against",root/"base/app","--json"]}[op]
                        r=native(exe,root,*cmd,timeout=max(.01,120-(time.monotonic()-start))); result=f"exit={r.returncode} "+(r.stdout+r.stderr)[:2800]
                        if op=="fix" and not r.returncode and r.stdout.strip():
                            edits=json.loads(r.stdout)["edits"]
                            for f in FILES:
                                path=work/f; buf=path.read_bytes()
                                for e in reversed([e for e in edits if Path(e["path"]).resolve()==path.resolve()]):
                                    buf=buf[:e["startByte"]]+e["replacement"].encode()+buf[e["endByte"]:]
                                path.write_bytes(buf)
                history.append([a,result]); events.append(op)
            if status in ("submitted","timeout"): break
        except subprocess.TimeoutExpired: status="timeout"; break
        except (KeyError,ValueError,TypeError,OSError): history.append(["invalid","请使用规定的 JSON 协议"])
    elapsed=time.monotonic()-start
    return dict(task=task,arm=arm,model=model,status=status,seconds=round(elapsed,2),operations=events,
                inputBytes=sent,outputBytes=received,correct=grade(exe,work,task))


def main():
    p=argparse.ArgumentParser(description=__doc__); p.add_argument("--compiler",type=Path,required=True)
    p.add_argument("--model",required=True); a=p.parse_args(); exe=a.compiler.resolve()
    with tempfile.TemporaryDirectory(prefix="zeno-m2-interactive-") as tmp:
        root=Path(tmp)
        for task in PROMPTS:
            case=root/task; prepare(case,task)
            assert not grade(exe,case,task)
            reference(case,task); assert grade(exe,case,task)
        order=[(t,arm) for t in PROMPTS for arm in "ABC"]; random.Random(29).shuffle(order)
        def run(row):
            t,arm=row; dest=root/(t+arm)
            # Baseline is the original valid, unmigrated two-package fixture.
            dest.mkdir(); shutil.copytree(ROOT/"tests/spec/context-query/dependencyDiscovery",dest/"base")
            return trial(exe,t,arm,a.model,dest)
        with ThreadPoolExecutor(3) as pool:
            for row in pool.map(run,order): print(json.dumps(row),flush=True)


if __name__=="__main__": main()
