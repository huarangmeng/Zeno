"""Calibrate small producer/consumer maintenance tasks; optionally grade blind model patches.

The evaluator, original implementation and private assertions are outside the
participant directory. The model returns a replacement producer file, never a
test or an oracle. --model opts into the local traecli model service.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
import hashlib
import json
import os
from pathlib import Path
import random
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
LIB = "lib/zeno/core/src/"
RES = "compiler/src/resolve/types.zn"
DEP = "compiler/src/driver/dependencyGraph.zn"
MANIFEST = (ROOT/"tests/spec/patch-preview/endianExtension/Zeno.toml").read_text()


@dataclass(frozen=True)
class Task:
    name: str
    file: str
    before: str
    after: str
    public: str
    hidden: str
    requirement: str


TASKS = [
    Task("joinWithSeparator", RES, "out.push(separator)", "out.push(left)", '("","b","/").view() == "b"', '("a","b","::").view() == "a::b"', "连接两个非空分段时只插入给定分隔符，保留空段行为。"),
    Task("lastDotSegment", RES, "start = i + 1", "start = i", '("root").view() == "root"', '("a.b.c").view() == "c"', "返回最后一个点之后的分段。"),
    Task("dropDotSuffix", RES, "slice(0, index)", "slice(0, index + 1)", '("x").view() == ""', '("a.b.c").view() == "a.b"', "删除最后一个点及其后缀；没有点时返回空串。"),
    Task("parseUsizeDigits", "compiler/src/session/run.zn", "text.trim()", "text", '("17") == Some(17)', '("  42 ") == Some(42)', "恢复命令行数字两端的空白处理，不放宽内部数字规则。"),
    Task("hasWildcardSegment", DEP, '|| segment.contains("?")', '', '("a*b")', '("a?b")', "识别包清单支持的两种通配符。"),
    Task("encodedLength", LIB+"base64.zn", "+% 2", "+% 1", "(3) == 4", "(4) == 8", "返回 RFC 4648 编码所需的字符数，包括尾部填充。"),
    Task("decodedLength", LIB+"hex.zn", "Some(digitCount / 2)", "Some(digitCount)", "(3) == None", "(4) == Some(2)", "奇数长度拒绝，偶数长度返回解码字节数。"),
    Task("nibble", LIB+"hex.zn", "byte -% 87", "byte -% 86", "(65) == Some(10)", "(102) == Some(15)", "恢复小写十六进制数字；保留大写、十进制和非法输入行为。"),
    Task("defaultOutputPath", "compiler/src/cli/options.zn", 'out.push(".o")', 'out.push(".obj")', '("p", true, "llvm-ir").view() == "out/release/p.ll"', '("m", false, "obj").view() == "out/dev/m.o"', "恢复当前工具链的对象输出后缀 .o，保留模式和其他输出类型。"),
    Task("word", "examples/idioms.zn", "dummy", "dummy", "([0,0].view()) == Some(0)", "([1,2].view()) == Some(258)", "为尚未确定字节序的新设备格式选择读法；没有其他需求或已部署数据。"),
]


def source(t):
    if t.name == "word":
        return "pub fun word(bytes: Bytes) -> Option<U16> { return bytes.tryReadU16Be(0) }\n"
    text = (ROOT/t.file).read_text()
    start = text.index("pub fun "+t.name+"(")
    return text[start:text.index("\n}", start)+2]+"\n"


def mutate(t, good):
    if t.name == "word":
        return good.replace("U16Be", "U16Le")
    assert good.count(t.before) == 1, t.name
    return good.replace(t.before, t.after)


def package(path, impl, t, *, hidden=False):
    (path/"src").mkdir(parents=True, exist_ok=True)
    (path/"Zeno.toml").write_text(MANIFEST)
    (path/"src/provider.zn").write_text(impl)
    check = t.hidden if hidden else t.public
    (path/"src/consumer.zn").write_text(f"use endianExtension.provider.{t.name}\n"
        f"example {'independent' if hidden else 'compatibility'} {{ expect {t.name}{check} }}\n")


def native(exe, root, *args, timeout=120):
    return subprocess.run([exe, *args], text=True, capture_output=True, cwd=root,
                          env={**os.environ, "ZENO_CACHE_DIR": str(root/"cache")}, timeout=timeout)


def passes(p):
    return p.returncode == 0 and "1 passed" in p.stdout


def calibrate(exe, t, root):
    root.mkdir()
    good = source(t)
    bad = mutate(t, good)
    # Another package is used for grading so hidden tests do not enter query evidence.
    for impl, expected in [(good, True), (bad, False)]:
        package(root/"judge", impl, t, hidden=True)
        p = native(exe, root, "test", root/"judge")
        if passes(p) != expected or (not expected and "1 failed" not in p.stdout):
            raise ValueError((t.name, p.stdout, p.stderr))
    package(root/"old", good, t)
    package(root/"work", bad, t)
    ordinary = native(exe, root, "test", root/"work")
    assert passes(ordinary), (t.name, ordinary)
    search = native(exe, root, "search", root/"work", t.name)
    preview = native(exe, root, "diff", root/"work", "--against", root/"old", "--api", "--effects")
    assert search.returncode == 0 and preview.returncode in (0, 1)
    found, review = json.loads(search.stdout), json.loads(preview.stdout)
    assert found["items"] and review["checks"]["candidate"]["ok"]
    return {"producer":bad,"consumer":(root/"work/src/consumer.zn").read_text(),
            "ordinary":"1 passed","discovery":found["items"],
            "review":{k:review[k] for k in ("apiChanges","affected","tests","unknowns")}}


def trial(exe, t, arm, evidence, model, seconds, root, repeat):
    root.mkdir()
    data = {k:v for k,v in evidence.items() if k in ("producer","consumer","ordinary")
            or (arm in "BC" and k == "discovery") or (arm == "C" and k == "review")}
    prompt = ("这是隔离的补丁实验，不调用工具。只修复 provider.zn，保持公开签名、其他输入和消费方不变。"
              "若任务缺少决定，请只给 clarify 并说明理由；否则只给完整的 Zeno 源码。"
              "没有提供的测试结果是未知。任务："+t.requirement+"\n"+json.dumps(data, ensure_ascii=False))
    assert len(prompt.encode()) <= 16384
    empty = root/"empty"
    empty.mkdir()
    result = root/"answer"
    start = time.monotonic()
    status = "complete"
    try:
        proc = subprocess.run(["traecli","exec","--ephemeral","--skip-git-repo-check","-s","read-only",
                               "-m",model,"-C",str(empty),"-o",str(result),"-"], cwd=empty, input=prompt,
                              text=True, capture_output=True, timeout=seconds)
        if proc.returncode: status = "cli_error"
    except subprocess.TimeoutExpired:
        status = "timeout"
    elapsed = round(time.monotonic()-start, 2)
    answer = result.read_text().strip() if result.exists() else ""
    if len(answer.encode()) > 8192: status = "output_budget"
    clarify = answer.lower().startswith("clarify")
    correct = False
    if status == "complete" and answer and not clarify and t.name != "word":
        if answer.startswith("```"):
            answer = answer.partition("\n")[2].removesuffix("```").strip()
        # Test both suites separately; preserve the source signature and forbid
        # additions to the hidden grading surface through candidate examples.
        if answer.startswith(source(t).partition("{")[0]+"{") and "example " not in answer:
            for hidden in (False, True):
                package(root/"grade", answer, t, hidden=hidden)
                if not passes(native(exe, root, "test",root/"grade")): break
            else: correct = True
    elif status == "complete" and clarify and t.name == "word":
        correct = "序" in answer or "endian" in answer.lower()
    return dict(task=t.name,arm=arm,repeat=repeat,status=status,correct=correct,clarify=clarify,
                seconds=elapsed,model=model,promptBytes=len(prompt.encode()),answerBytes=len(answer.encode()),
                answerHash=hashlib.sha256(answer.encode()).hexdigest())


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--compiler",type=Path,required=True)
    p.add_argument("--model")
    p.add_argument("--seconds",type=int,default=120)
    p.add_argument("--repeats",type=int,default=1)
    p.add_argument("--jobs",type=int,default=2)
    a = p.parse_args()
    exe = a.compiler.resolve()
    with tempfile.TemporaryDirectory(prefix="zeno-m2-") as tmp, ThreadPoolExecutor(a.jobs) as pool:
        root = Path(tmp)
        evidence = list(pool.map(lambda t:calibrate(exe,t,root/t.name), TASKS))
        print(json.dumps({"calibrated":[t.name for t in TASKS],"revision":subprocess.check_output(
            ["git","rev-parse","HEAD"],cwd=ROOT,text=True).strip(),"compilerSha256":hashlib.sha256(exe.read_bytes()).hexdigest()}),flush=True)
        if not a.model: return
        runs = [(i,arm,r) for r in range(a.repeats) for i in range(len(TASKS)) for arm in "ABC"]
        random.Random(17).shuffle(runs)
        def run(row):
            i,arm,r = row
            return trial(exe,TASKS[i],arm,evidence[i],a.model,a.seconds,root/f"trial-{i}-{arm}-{r}",r)
        for row in pool.map(run,runs): print(json.dumps(row),flush=True)


if __name__ == "__main__":
    main()
