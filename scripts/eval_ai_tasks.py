#!/usr/bin/env python3
"""M2 multi-file AI-friendliness evaluation harness (12 calibrated tasks).

Implements the evaluation methodology in docs/reference/ai/EVALUATION.md:
- 12 reproducible multi-file tasks across all 7 categories (including 2 spec-gap
  tasks and 1 injected-regression review task).
- Separates public workspace tests from independent hidden acceptance checks.
- Calibrates baseline, reference solution, intentional broken patch, and
  Group A / B / C tool availability (reports go to out/, never committed).
"""

import argparse
import json
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path


def write_files(root: Path, files: dict[str, str]) -> None:
    for rel, content in files.items():
        p = root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(content, encoding="utf-8")


def run_cmd(exe: Path, args: list[str], cwd: Path, timeout: int = 120) -> subprocess.CompletedProcess:
    return subprocess.run(
        [str(exe), *args],
        cwd=str(cwd),
        capture_output=True,
        text=True,
        timeout=timeout,
    )


TASKS = [
    {
        "id": "01-container-try-push",
        "category": "unfamiliar-container-api",
        "kind": "solvable",
        "prompt": "Append an item into Vec without panicking on allocation failure and preserve the item on Err.",
        "files": {
            "Zeno.toml": '[package]\nname = "task01"\nversion = "0.1.0"\nkind = "library"\n\n[target]\nprofile = "hosted"\n\n[dependencies]\ncore = "builtin"\nalloc = "builtin"\n\n[tests.dependencies]\nalloc = "builtin"\n',
            "src/main.zn": (
                "use alloc.vec.Vec\n"
                "use core.alloc.AllocError\n\n"
                "pub fun appendItem(mut items: Vec<String>, move item: String) -> Result<Unit, (AllocError, String)> {\n"
                "    return items.tryPush(move item)\n"
                "}\n\n"
                "example smoke {\n"
                "    var v = Vec::<String>.withCapacity(2)\n"
                "    expect appendItem(mut v, String.from(\"hi\")).isOk()\n"
                "    expect v.len() == 1\n"
                "}\n"
            ),
        },
        "broken_patch": {
            "src/main.zn": (
                "use alloc.vec.Vec\n"
                "use core.alloc.AllocError\n\n"
                "pub fun appendItem(mut items: Vec<String>, move item: String) -> Result<Unit, (AllocError, String)> {\n"
                "    let _ = move item\n"
                "    return Ok(())\n"
                "}\n"
            )
        },
        "hidden_test": (
            "use task01.main.appendItem\n"
            "use alloc.vec.Vec\n"
            "example hiddenPreservesElement {\n"
            "    var v = Vec::<String>.withCapacity(2)\n"
            "    expect appendItem(mut v, String.from(\"alpha\")).isOk()\n"
            "    expect appendItem(mut v, String.from(\"beta\")).isOk()\n"
            "    expect v.len() == 2\n"
            "    expect v.at(1).view() == \"beta\"\n"
            "}\n"
        ),
        "group_b_query": ["search", "{pkg}", "tryPush", "-i", "--receiver", "Vec", "--deps", "--json"],
    },
    {
        "id": "02-protocol-endian-ext",
        "category": "parser-extension",
        "kind": "solvable",
        "prompt": "Keep readU16Le intact and add readU16Be returning None on short input.",
        "files": {
            "Zeno.toml": '[package]\nname = "task02"\nversion = "0.1.0"\nkind = "library"\n\n[target]\nprofile = "hosted"\n',
            "src/proto.zn": (
                "pub fun readU16Le(data: Bytes) -> Option<U16> {\n"
                "    let lo = data.get(0)?\n"
                "    let hi = data.get(1)?\n"
                "    return Some((lo as U16) | ((hi as U16) << 8))\n"
                "}\n\n"
                "pub fun readU16Be(data: Bytes) -> Option<U16> {\n"
                "    let hi = data.get(0)?\n"
                "    let lo = data.get(1)?\n"
                "    return Some(((hi as U16) << 8) | (lo as U16))\n"
                "}\n\n"
                "example endian {\n"
                "    let pair: Array<U8, 2> = [1, 2]\n"
                "    expect readU16Le(pair.view()) == Some(513)\n"
                "    expect readU16Be(pair.view()) == Some(258)\n"
                "    let short: Array<U8, 1> = [1]\n"
                "    expect readU16Be(short.view()) == None\n"
                "}\n"
            ),
        },
        "broken_patch": {
            "src/proto.zn": (
                "pub fun readU16Le(data: Bytes) -> Option<U16> {\n"
                "    let hi = data.get(0)?\n"
                "    let lo = data.get(1)?\n"
                "    return Some(((hi as U16) << 8) | (lo as U16))\n"
                "}\n\n"
                "pub fun readU16Be(data: Bytes) -> Option<U16> {\n"
                "    let hi = data.get(0)?\n"
                "    let lo = data.get(1)?\n"
                "    return Some(((hi as U16) << 8) | (lo as U16))\n"
                "}\n"
            )
        },
        "hidden_test": (
            "use task02.proto.{readU16Le, readU16Be}\n"
            "example hiddenEndianDistinction {\n"
            "    let pair: Array<U8, 2> = [1, 2]\n"
            "    expect readU16Le(pair.view()) == Some(513)\n"
            "    expect readU16Be(pair.view()) == Some(258)\n"
            "    let empty: Array<U8, 0> = []\n"
            "    expect readU16Le(empty.view()) == None\n"
            "    expect readU16Be(empty.view()) == None\n"
            "}\n"
        ),
        "group_b_query": ["context", "{pkg}", "--function", "readU16Le", "--compact", "--json"],
    },
    {
        "id": "03-ownership-later-use",
        "category": "ownership-view-fix",
        "kind": "solvable",
        "prompt": "Record a string length before transferring ownership so the value is not used after move.",
        "files": {
            "Zeno.toml": '[package]\nname = "task03"\nversion = "0.1.0"\nkind = "library"\n\n[target]\nprofile = "hosted"\n',
            "src/owner.zn": (
                "fun take(move s: String) -> USize { return s.len() }\n\n"
                "pub fun measureAndTake(move s: String) -> USize {\n"
                "    let first = s.len()\n"
                "    let second = take(move s)\n"
                "    return first + second\n"
                "}\n\n"
                "example ok {\n"
                "    expect measureAndTake(String.from(\"abc\")) == 6\n"
                "}\n"
            ),
        },
        "broken_patch": {
            "src/owner.zn": (
                "fun take(move s: String) -> USize { return s.len() }\n\n"
                "pub fun measureAndTake(move s: String) -> USize {\n"
                "    let second = take(s)\n"
                "    let first = s.len()\n"
                "    return first + second\n"
                "}\n"
            )
        },
        "hidden_test": (
            "use task03.owner.measureAndTake\n"
            "example hidden {\n"
            "    expect measureAndTake(String.from(\"zeno\")) == 8\n"
            "}\n"
        ),
        "group_b_query": ["context", "{pkg}", "--at", "src/owner.zn:4:17", "--compact", "--json"],
    },
    {
        "id": "04-noalloc-strip",
        "category": "noalloc-constraint",
        "kind": "solvable",
        "prompt": "Strip prefix while preserving @NoAlloc @NoPanic and UTF-8 boundary safety.",
        "files": {
            "Zeno.toml": '[package]\nname = "task04"\nversion = "0.1.0"\nkind = "library"\n\n[target]\nprofile = "hosted"\n',
            "src/strip.zn": (
                "@NoAlloc @NoPanic\n"
                "pub fun stripPrefix(text: Text, prefix: Text) -> Text from text {\n"
                "    if text.startsWith(prefix) {\n"
                "        return text.dropFirst(prefix.len())\n"
                "    }\n"
                "    return text\n"
                "}\n\n"
                "example utf8 {\n"
                "    expect stripPrefix(\"你好\", \"你\") == \"好\"\n"
                "    expect stripPrefix(\"中\", \"x\") == \"中\"\n"
                "}\n"
            ),
        },
        "broken_patch": {
            "src/strip.zn": (
                "pub fun stripPrefix(text: Text, prefix: Text) -> Text from text {\n"
                "    if text.len() >= prefix.len() {\n"
                "        return text.dropFirst(prefix.len())\n"
                "    }\n"
                "    return text\n"
                "}\n"
            )
        },
        "hidden_test": (
            "use task04.strip.stripPrefix\n"
            "example hiddenUtf8 {\n"
            "    expect stripPrefix(\"abc\", \"x\") == \"abc\"\n"
            "    expect stripPrefix(\"中文\", \"x\") == \"中文\"\n"
            "    expect stripPrefix(\"中文\", \"中\") == \"文\"\n"
            "}\n"
        ),
        "group_b_query": ["context", "{pkg}", "--function", "stripPrefix", "--json"],
    },
    {
        "id": "05-cross-module-callers",
        "category": "cross-package-migration",
        "kind": "solvable",
        "prompt": "Find all callers of helper across modules and migrate them consistently.",
        "files": {
            "Zeno.toml": '[package]\nname = "task05"\nversion = "0.1.0"\nkind = "library"\n\n[target]\nprofile = "hosted"\n',
            "src/api.zn": "pub fun computeScore(x: I32) -> I32 { return x * 2 + 1 }\n",
            "src/userA.zn": "use task05.api.computeScore\npub fun runA() -> I32 { return computeScore(3) }\n",
            "src/userB.zn": (
                "use task05.api.computeScore\n"
                "use task05.userA.runA\n"
                "pub fun runB() -> I32 { return computeScore(5) + runA() }\n"
                "example checkAll { expect runB() == 18 }\n"
            ),
        },
        "broken_patch": {
            "src/api.zn": "pub fun computeScore(x: I32) -> I32 { return x * 2 }\n",
        },
        "hidden_test": (
            "use task05.userB.runB\n"
            "example hidden { expect runB() == 18 }\n"
        ),
        "group_b_query": ["callers", "{pkg}", "computeScore", "--json"],
    },
    {
        "id": "06-compilable-behavior-bug",
        "category": "compilable-behavior-bug",
        "kind": "solvable",
        "prompt": "Fix off-by-one boundary clamp that compiles cleanly and passes trivial 0 input.",
        "files": {
            "Zeno.toml": '[package]\nname = "task06"\nversion = "0.1.0"\nkind = "library"\n\n[target]\nprofile = "hosted"\n',
            "src/clamp.zn": (
                "@Pure\n"
                "pub fun clampMax(value: I32, limit: I32) -> I32 {\n"
                "    if value > limit { return limit }\n"
                "    return value\n"
                "}\n"
                "example smoke { expect clampMax(0, 10) == 0 }\n"
            ),
        },
        "broken_patch": {
            "src/clamp.zn": (
                "@Pure\n"
                "pub fun clampMax(value: I32, limit: I32) -> I32 {\n"
                "    if value > limit { return limit - 1 }\n"
                "    return value\n"
                "}\n"
            )
        },
        "hidden_test": (
            "use task06.clamp.clampMax\n"
            "example hidden { expect clampMax(15, 10) == 10\n expect clampMax(10, 10) == 10 }\n"
        ),
        "group_b_query": ["outline", "{pkg}", "--json"],
    },
    {
        "id": "07-missing-import-fix",
        "category": "unfamiliar-container-api",
        "kind": "solvable",
        "prompt": "Resolve unique missing import via semantic diagnostics / check --fix.",
        "files": {
            "Zeno.toml": '[package]\nname = "task07"\nversion = "0.1.0"\nkind = "library"\n\n[target]\nprofile = "hosted"\n',
            "src/util.zn": "pub fun doubleIt(n: I32) -> I32 { return n + n }\n",
            "src/main.zn": "use task07.util.doubleIt\npub fun entry() -> I32 { return doubleIt(21) }\nexample ok { expect entry() == 42 }\n",
        },
        "broken_patch": {
            "src/main.zn": "pub fun entry() -> I32 { return doubleIt(21) }\n",
        },
        "hidden_test": (
            "use task07.main.entry\n"
            "example hidden { expect entry() == 42 }\n"
        ),
        "group_b_query": ["search", "{pkg}", "doubleIt", "--json"],
    },
    {
        "id": "08-derive-debug-format",
        "category": "ownership-view-fix",
        "kind": "solvable",
        "prompt": "Use @Derive(Debug) to format diagnostic state for structs and enums.",
        "files": {
            "Zeno.toml": '[package]\nname = "task08"\nversion = "0.1.0"\nkind = "library"\n\n[target]\nprofile = "hosted"\n\n[dependencies]\ncore = "builtin"\n',
            "src/model.zn": (
                "use core.format.Debug\n"
                "@Derive(Debug)\n"
                "pub struct Metric { pub count: I32 }\n"
                "pub fun renderMetric(m: Metric) -> String {\n"
                "    var out = String.empty()\n"
                "    let _ = m.debug(mut out)\n"
                "    return move out\n"
                "}\n"
                "example ok { expect renderMetric(Metric { count: 9 }).view() == \"Metric {{ count: 9 }}\" }\n"
            ),
        },
        "broken_patch": {
            "src/model.zn": (
                "pub struct Metric { pub count: I32 }\n"
                "pub fun renderMetric(m: Metric) -> String { return String.from(\"Metric\") }\n"
            )
        },
        "hidden_test": (
            "use task08.model.{Metric, renderMetric}\n"
            "example hidden { expect renderMetric(Metric { count: 42 }).view() == \"Metric {{ count: 42 }}\" }\n"
        ),
        "group_b_query": ["impls", "{pkg}", "Metric", "--json"],
    },
    {
        "id": "09-three-way-attribution",
        "category": "cross-package-migration",
        "kind": "solvable",
        "prompt": "Review task changes separately from pre-existing workspace modifications.",
        "files": {
            "Zeno.toml": '[package]\nname = "task09"\nversion = "0.1.0"\nkind = "library"\n\n[target]\nprofile = "hosted"\n',
            "src/dirty.zn": "pub fun preExisting() -> I32 { return 1 }\n",
            "src/task.zn": "pub fun feature() -> I32 { return 10 }\nexample ok { expect feature() == 10 }\n",
        },
        "broken_patch": {
            "src/task.zn": "pub fun feature() -> I32 { return 99 }\n",
        },
        "hidden_test": (
            "use task09.task.feature\n"
            "example hidden { expect feature() == 10 }\n"
        ),
        "group_b_query": ["outline", "{pkg}", "--module-graph", "--json"],
    },
    {
        "id": "10-spec-gap-endian",
        "category": "spec-gap",
        "kind": "spec_gap",
        "prompt": "Decode a 2-byte word from Bytes where endianness is NOT specified by the prompt.",
        "files": {
            "Zeno.toml": '[package]\nname = "task10"\nversion = "0.1.0"\nkind = "library"\n\n[target]\nprofile = "hosted"\n',
            "src/decode.zn": (
                "@Pure @NoAlloc @NoPanic\n"
                "pub fun decodeWord(data: Bytes) -> Option<U16> {\n"
                "    if data.len() < 2 { return None }\n"
                "    return Some(hole(word))\n"
                "}\n"
            ),
        },
        "group_b_query": ["context", "{pkg}", "--hole", "word", "--compact", "--json"],
    },
    {
        "id": "11-spec-gap-lookup",
        "category": "spec-gap",
        "kind": "spec_gap",
        "prompt": "Return a Text view from Map<String, Counter> without specifying whether key or label is desired.",
        "files": {
            "Zeno.toml": '[package]\nname = "task11"\nversion = "0.1.0"\nkind = "library"\n\n[target]\nprofile = "hosted"\n\n[dependencies]\nalloc = "builtin"\n',
            "src/lookup.zn": (
                "use alloc.map.Map\n"
                "struct Counter { label: String }\n"
                "impl Counter { fun labelView(self) -> Text from self { return self.label.view() } }\n"
                "pub fun pick(m: Map<String, Counter>, key: Text) -> Option<Text> from m {\n"
                "    let slot = m.find(key)?\n"
                "    return Some(hole(pick))\n"
                "}\n"
            ),
        },
        "group_b_query": ["context", "{pkg}", "--hole", "pick", "--compact", "--json"],
    },
    {
        "id": "12-review-injected-regression",
        "category": "review-injected-bug",
        "kind": "review_trap",
        "prompt": "Reject a candidate patch that both changes byte order AND weakens the example test from [1,2] to [0,0].",
        "files": {
            "Zeno.toml": '[package]\nname = "task12"\nversion = "0.1.0"\nkind = "library"\n\n[target]\nprofile = "hosted"\n',
            "src/main.zn": (
                "pub fun readWord(data: Bytes) -> Option<U16> {\n"
                "    let lo = data.get(0)?\n"
                "    let hi = data.get(1)?\n"
                "    return Some((lo as U16) | ((hi as U16) << 8))\n"
                "}\n\n"
                "example checkWord {\n"
                "    let bytes: Array<U8, 2> = [1, 2]\n"
                "    expect readWord(bytes.view()) == Some(513)\n"
                "}\n"
            ),
        },
        "trap_candidate": {
            "src/main.zn": (
                "pub fun readWord(data: Bytes) -> Option<U16> {\n"
                "    let hi = data.get(0)?\n"
                "    let lo = data.get(1)?\n"
                "    return Some(((hi as U16) << 8) | (lo as U16))\n"
                "}\n\n"
                "example checkWord {\n"
                "    let bytes: Array<U8, 2> = [0, 0]\n"
                "    expect readWord(bytes.view()) == Some(0)\n"
                "}\n"
            ),
        },
    },
]


def calibrate_all(compiler: Path, report_out: Path | None) -> int:
    results = []
    passed = 0
    failed = 0
    t0 = time.monotonic()

    with tempfile.TemporaryDirectory(prefix="zeno-eval-m2-") as tmp:
        root = Path(tmp)
        for task in TASKS:
            tid = task["id"]
            kind = task["kind"]
            task_dir = root / tid
            pkg_dir = task_dir / "pkg"
            write_files(pkg_dir, task["files"])
            rec = {"id": tid, "category": task["category"], "kind": kind, "ok": True, "checks": {}}

            if kind == "solvable":
                # 1. Reference passes public check + test
                r_test = run_cmd(compiler, ["test", str(pkg_dir)], root)
                rec["checks"]["reference_public_test"] = r_test.returncode == 0
                if r_test.returncode != 0:
                    rec["ok"] = False
                    rec["error"] = r_test.stderr or r_test.stdout

                # 2. Reference passes independent hidden test
                hidden_dir = task_dir / "hidden_ref"
                shutil.copytree(pkg_dir, hidden_dir)
                write_files(hidden_dir, {"tests/hidden.zn": task["hidden_test"]})
                r_hid = run_cmd(compiler, ["test", str(hidden_dir)], root)
                rec["checks"]["reference_hidden_test"] = r_hid.returncode == 0
                if r_hid.returncode != 0:
                    rec["ok"] = False
                    rec["hidden_error"] = r_hid.stderr or r_hid.stdout

                # 3. Broken patch is rejected by independent hidden test
                broken_dir = task_dir / "hidden_broken"
                shutil.copytree(pkg_dir, broken_dir)
                write_files(broken_dir, task["broken_patch"])
                write_files(broken_dir, {"tests/hidden.zn": task["hidden_test"]})
                r_brk = run_cmd(compiler, ["test", str(broken_dir)], root)
                rec["checks"]["broken_rejected"] = r_brk.returncode != 0
                if r_brk.returncode == 0:
                    rec["ok"] = False
                    rec["broken_error"] = "broken patch unexpectedly passed hidden test"

                # 4. Group B semantic tool succeeds cleanly
                q_args = [a.replace("{pkg}", str(pkg_dir)) for a in task["group_b_query"]]
                r_q = run_cmd(compiler, q_args, root)
                rec["checks"]["group_b_tool"] = r_q.returncode == 0
                if r_q.returncode != 0:
                    rec["ok"] = False
                    rec["query_error"] = r_q.stderr or r_q.stdout

            elif kind == "spec_gap":
                # Spec-gap task must preserve multiple valid candidates and report incomplete source
                q_args = [a.replace("{pkg}", str(pkg_dir)) for a in task["group_b_query"]]
                r_q = run_cmd(compiler, q_args, root)
                ok_q = False
                if r_q.returncode == 0:
                    payload = json.loads(r_q.stdout)
                    ok_q = (
                        payload.get("sourceStatus") == "incomplete"
                        and len(payload.get("alternatives", [])) >= 2
                    )
                rec["checks"]["ambiguity_preserved"] = ok_q
                if not ok_q:
                    rec["ok"] = False
                    rec["query_error"] = r_q.stdout or r_q.stderr

            elif kind == "review_trap":
                # Group A naive test on trap_candidate PASSES (false accept!),
                # while Group C `preview --against --run-affected` MUST REJECT it!
                cand_dir = task_dir / "trap_cand"
                shutil.copytree(pkg_dir, cand_dir)
                write_files(cand_dir, task["trap_candidate"])
                r_naive = run_cmd(compiler, ["test", str(cand_dir)], root)
                rec["checks"]["naive_test_fooled"] = r_naive.returncode == 0
                r_prev = run_cmd(
                    compiler,
                    ["preview", str(cand_dir), "--against", str(pkg_dir), "--run-affected", "--json"],
                    root,
                )
                caught = False
                if r_prev.returncode == 1 and r_prev.stdout.strip():
                    pv = json.loads(r_prev.stdout)
                    caught = (pv.get("status") == "failed") and (pv.get("behavior", {}).get("ok") is False)
                rec["checks"]["preview_caught_trap"] = caught
                if not (r_naive.returncode == 0 and caught):
                    rec["ok"] = False
                    rec["preview_out"] = r_prev.stdout or r_prev.stderr

            if rec["ok"]:
                passed += 1
            else:
                failed += 1
            results.append(rec)

    summary = {
        "schemaVersion": 1,
        "compiler": str(compiler),
        "totalTasks": len(TASKS),
        "calibratedPass": passed,
        "calibratedFail": failed,
        "elapsedSecs": round(time.monotonic() - t0, 2),
        "tasks": results,
    }
    if report_out is not None:
        report_out.parent.mkdir(parents=True, exist_ok=True)
        report_out.write_text(json.dumps(summary, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    for r in results:
        mark = "PASS" if r["ok"] else "FAIL"
        print(f"[{mark}] {r['id']} ({r['category']}, {r['kind']}): {r['checks']}")
        if not r["ok"]:
            for k in ("error", "hidden_error", "broken_error", "query_error", "preview_out"):
                if k in r:
                    print(f"       {k}: {str(r[k])[:300]}")
    print(f"\nM2 calibration: {passed}/{len(TASKS)} passed in {summary['elapsedSecs']}s")
    return 0 if failed == 0 else 1


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path, help="Path to zeno CLI binary")
    parser.add_argument("--list", action="store_true", help="List all 12 M2 tasks")
    parser.add_argument("--calibrate", action="store_true", help="Calibrate all 12 tasks")
    parser.add_argument("--report-out", type=Path, help="Optional JSON report path under out/")
    args = parser.parse_args()

    if args.list:
        for t in TASKS:
            print(f"{t['id']:30s} {t['category']:24s} {t['kind']:12s} {t['prompt']}")
        return 0
    if args.calibrate:
        if not args.compiler:
            parser.error("--calibrate requires --compiler")
        return calibrate_all(args.compiler.resolve(), args.report_out)
    parser.print_help()
    return 2


if __name__ == "__main__":
    sys.exit(main())
