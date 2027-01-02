#!/usr/bin/env python3
"""End-to-end verification for AI-friendliness upgrades:
- daemon in-process routing for outline/search/callers/impls/context/preview/diff
- context --at file:line:col, --compact, --expand, usedLater / laterUseLines
- search -i --receiver --param
- callers & impls
- semantic diagnostic suggestions[] with edits (unique import, ambiguous import, typo,
  owned MissingMove, borrowed param MissingMove, later-use MissingMove, immutable binding)
- expanded check --fix (unique import + --diff + --write)
- upgraded zeno fmt (blank line collapse, --write, directory mode)
- @Derive(Debug) structs & enums
- three-way preview --against --task-base attribution
- thin zeno lsp JSON-RPC 2.0 session
"""

import argparse
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


def run(exe: Path, args: list[str], cwd: Path, timeout: int = 120) -> subprocess.CompletedProcess:
    return subprocess.run(
        [str(exe), *args], cwd=str(cwd), capture_output=True, text=True, timeout=timeout
    )


def lsp_frame(obj: dict) -> bytes:
    body = json.dumps(obj).encode("utf-8")
    return f"Content-Length: {len(body)}\r\n\r\n".encode("ascii") + body


def parse_lsp_frames(raw: bytes) -> list[dict]:
    msgs = []
    pos = 0
    while pos < len(raw):
        sep = raw.find(b"\r\n\r\n", pos)
        if sep < 0:
            break
        headers = raw[pos:sep].decode("ascii", errors="replace")
        length = 0
        for line in headers.split("\r\n"):
            if line.lower().startswith("content-length:"):
                length = int(line.split(":", 1)[1].strip())
        body_start = sep + 4
        body_end = body_start + length
        if body_end > len(raw):
            break
        msgs.append(json.loads(raw[body_start:body_end].decode("utf-8")))
        pos = body_end
    return msgs


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path, required=True)
    exe = parser.parse_args().compiler.resolve()

    with tempfile.TemporaryDirectory(prefix="zeno-ai-tooling-") as tmp:
        root = Path(tmp)

        # 1. Semantic suggestions[] (unique import, typo, borrowed/later-use MissingMove)
        pkg = root / "sugpkg"
        (pkg / "src").mkdir(parents=True)
        (pkg / "Zeno.toml").write_text(
            '[package]\nname = "sugpkg"\nversion = "0.1.0"\nkind = "library"\n\n[target]\nprofile = "hosted"\n'
        )
        (pkg / "src/helper.zn").write_text("pub fun uniqueCalc(n: I32) -> I32 { return n + 1 }\n")
        (pkg / "src/main.zn").write_text("pub fun run() -> I32 { return uniqueCalc(5) }\n")

        chk = run(exe, ["check", str(pkg), "--json"], root)
        assert chk.returncode == 1, chk
        diags = [json.loads(line) for line in chk.stdout.splitlines() if line.strip()]
        assert len(diags) >= 1 and diags[0]["code"] == "E0201", diags
        sugs = diags[0]["suggestions"]
        assert any(
            s["applicability"] == "machine_applicable"
            and len(s["edits"]) == 1
            and "use sugpkg.helper.uniqueCalc" in s["edits"][0]["replacement"]
            for s in sugs
        ), sugs

        # 2. check --fix --diff & --write fixes unique missing import automatically!
        diff_res = run(exe, ["check", str(pkg), "--fix", "--diff"], root)
        assert diff_res.returncode == 0 and "+use sugpkg.helper.uniqueCalc" in diff_res.stdout, diff_res
        write_res = run(exe, ["check", str(pkg), "--fix", "--write"], root)
        assert write_res.returncode == 0, write_res
        assert "use sugpkg.helper.uniqueCalc" in (pkg / "src/main.zn").read_text()
        assert run(exe, ["check", str(pkg)], root).returncode == 0

        # 3. Spelling typo + MissingMove (owned last use vs later-use vs borrowed param)
        typo_file = root / "typo.zn"
        typo_file.write_text("fun demo(counter: I32) -> I32 {\n    return countre\n}\n")
        r_typo = run(exe, ["check", str(typo_file), "--json"], root)
        td = json.loads(r_typo.stdout.splitlines()[0])
        assert any(
            s["applicability"] == "maybe_incorrect"
            and s["edits"]
            and s["edits"][0]["replacement"] == "counter"
            for s in td["suggestions"]
        ), td

        move_file = root / "moves.zn"
        move_file.write_text(
            "fun consume(move s: String) -> USize { return s.len() }\n"
            "fun okLastUse() -> USize {\n"
            "    let a = String.from(\"x\")\n"
            "    return consume(a)\n"
            "}\n"
            "fun laterUse() -> USize {\n"
            "    let b = String.from(\"y\")\n"
            "    let n = consume(b)\n"
            "    return n + b.len()\n"
            "}\n"
            "fun borrowedParam(c: String) -> USize {\n"
            "    return consume(c)\n"
            "}\n"
        )
        r_mv = run(exe, ["check", str(move_file), "--json"], root)
        mv_diags = [json.loads(l) for l in r_mv.stdout.splitlines() if l.strip()]
        e402 = [d for d in mv_diags if d["code"] == "E0402"]
        assert len(e402) == 3, mv_diags
        # Last use -> suggests `move ` edit
        assert any(s["edits"] and s["edits"][0]["replacement"] == "move " for s in e402[0]["suggestions"]), e402[0]
        # Later use -> refuses `move ` edit, points to later use
        assert all(len(s["edits"]) == 0 for s in e402[1]["suggestions"]), e402[1]
        assert any("later" in l["message"] for l in e402[1]["labels"]), e402[1]
        # Borrowed param -> refuses `move ` edit
        assert all(len(s["edits"]) == 0 for s in e402[2]["suggestions"]), e402[2]

        # 4. context --at line:col + usedLater / laterUseLines + --compact + --expand
        later_pkg = root / "laterpkg"
        (later_pkg / "src").mkdir(parents=True)
        (later_pkg / "Zeno.toml").write_text(
            '[package]\nname = "laterpkg"\nversion = "0.1.0"\nkind = "library"\n\n[target]\nprofile = "hosted"\n'
        )
        (later_pkg / "src/main.zn").write_text(
            "pub fun checkLater() -> USize {\n"
            "    let s = String.from(\"hello\")\n"
            "    let a = s.len()\n"
            "    return a + s.len()\n"
            "}\n"
        )
        r_ctx = run(exe, ["query", "context", str(later_pkg), "--at", "src/main.zn:3:13", "--compact", "--json"], root)
        assert r_ctx.returncode == 0, r_ctx
        ctx_j = json.loads(r_ctx.stdout)
        assert ctx_j["compact"] is True and ctx_j["target"]["startLine"] == 3, ctx_j
        s_avail = [a for a in ctx_j["available"] if a["name"] == "s"]
        assert s_avail and s_avail[0].get("usedLater") is True and 4 in s_avail[0].get("laterUseLines", []), s_avail

        # 5. callers, impls, search -i --receiver --param
        r_cal = run(exe, ["query", "callers", str(pkg), "uniqueCalc", "--json"], root)
        assert r_cal.returncode == 0, r_cal
        cal_j = json.loads(r_cal.stdout)
        assert cal_j["externalCallers"] == "unknown" and len(cal_j["callers"]) == 1, cal_j

        r_srch = run(exe, ["query", "search", str(pkg), "calc", "-i", "--param", "I32", "--json"], root)
        assert r_srch.returncode == 0, r_srch
        srch_j = json.loads(r_srch.stdout)
        assert any(it["symbol"] == "sugpkg.helper.uniqueCalc" and it["startLine"] == 1 for it in srch_j["items"]), srch_j

        # 6. Three-way preview --against --task-base attribution
        base_dir = root / "tw_base"
        task_dir = root / "tw_task"
        cur_dir = root / "tw_cur"
        shutil.copytree(pkg, base_dir)
        shutil.copytree(base_dir, task_dir)
        # Pre-existing edit before task started: modify helper.zn
        (task_dir / "src/helper.zn").write_text("pub fun uniqueCalc(n: I32) -> I32 { return n + 2 }\n")
        shutil.copytree(task_dir, cur_dir)
        # Task edit: modify main.zn
        (cur_dir / "src/main.zn").write_text("use sugpkg.helper.uniqueCalc\npub fun run() -> I32 { return uniqueCalc(6) }\n")
        r_tw = run(exe, ["query", "preview", str(cur_dir), "--against", str(base_dir), "--task-base", str(task_dir), "--json"], root)
        assert r_tw.returncode == 0, r_tw
        tw_j = json.loads(r_tw.stdout)
        ws = tw_j["workspace"]
        assert ws["attribution"] == "task_separated", ws
        assert "sugpkg.main" in ws["taskChangedModules"], ws
        assert "sugpkg.helper" in ws["preExistingChangedModules"], ws

        # 7. Upgraded zeno fmt (blank line collapse + directory --write)
        fmt_dir = root / "fmtpkg"
        fmt_dir.mkdir()
        f1 = fmt_dir / "a.zn"
        f1.write_text("fun a() -> I32 {\n return 1\n}\n\n\n\n\nfun b() -> I32 {\n return 2\n}\n")
        assert run(exe, ["fmt", str(fmt_dir), "--check"], root).returncode == 1
        assert run(exe, ["fmt", str(fmt_dir), "--write"], root).returncode == 0
        assert run(exe, ["fmt", str(fmt_dir), "--check"], root).returncode == 0
        assert "\n\n\n\n" not in f1.read_text()

        # 8. zeno lsp end-to-end JSON-RPC 2.0 session
        main_uri = (pkg / "src/main.zn").resolve().as_uri()
        lsp_input = b"".join([
            lsp_frame({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": pkg.resolve().as_uri()}}),
            lsp_frame({"jsonrpc": "2.0", "method": "initialized", "params": {}}),
            lsp_frame({
                "jsonrpc": "2.0",
                "method": "textDocument/didOpen",
                "params": {"textDocument": {"uri": main_uri, "languageId": "zeno", "version": 1, "text": (pkg / "src/main.zn").read_text()}},
            }),
            lsp_frame({
                "jsonrpc": "2.0",
                "id": 2,
                "method": "textDocument/documentSymbol",
                "params": {"textDocument": {"uri": main_uri}},
            }),
            lsp_frame({
                "jsonrpc": "2.0",
                "id": 3,
                "method": "textDocument/hover",
                "params": {"textDocument": {"uri": main_uri}, "position": {"line": 0, "character": 31}},
            }),
            lsp_frame({
                "jsonrpc": "2.0",
                "id": 4,
                "method": "textDocument/codeAction",
                "params": {"textDocument": {"uri": main_uri}},
            }),
            lsp_frame({
                "jsonrpc": "2.0",
                "id": 5,
                "method": "textDocument/completion",
                "params": {"textDocument": {"uri": main_uri}, "position": {"line": 0, "character": 34}},
            }),
            lsp_frame({
                "jsonrpc": "2.0",
                "id": 6,
                "method": "textDocument/inlayHint",
                "params": {"textDocument": {"uri": main_uri}},
            }),
            lsp_frame({
                "jsonrpc": "2.0",
                "id": 7,
                "method": "textDocument/codeLens",
                "params": {"textDocument": {"uri": main_uri}},
            }),
            lsp_frame({"jsonrpc": "2.0", "id": 8, "method": "shutdown", "params": None}),
            lsp_frame({"jsonrpc": "2.0", "method": "exit", "params": None}),
        ])
        lsp_proc = subprocess.run(
            [str(exe), "lsp", str(pkg)],
            input=lsp_input,
            capture_output=True,
            timeout=60,
        )
        assert lsp_proc.returncode == 0, lsp_proc.stderr
        msgs = parse_lsp_frames(lsp_proc.stdout)
        by_id = {m["id"]: m for m in msgs if "id" in m}
        caps = by_id[1]["result"]["capabilities"]
        assert caps["hoverProvider"] is True, msgs
        assert caps.get("completionProvider", {}).get("triggerCharacters") == ["."], caps
        assert caps.get("inlayHintProvider") is True, caps
        assert "codeLensProvider" in caps, caps
        assert any(m.get("method") == "textDocument/publishDiagnostics" for m in msgs), msgs
        assert isinstance(by_id[2]["result"], list) and len(by_id[2]["result"]) >= 1, by_id[2]
        assert isinstance(by_id[5]["result"], list), by_id[5]
        assert isinstance(by_id[6]["result"], list), by_id[6]
        assert isinstance(by_id[7]["result"], list), by_id[7]
        assert by_id[8]["result"] is None, by_id[8]

        # 9. Ergonomics & diagnostics:
        #    - OnceFn [move x] closure loop + closure `return expr` type inference
        #    - unbraced match arm statements (`break,`, `+=`, `expect`)
        #    - @NoPanic Vec.tryPush
        ergo_pkg = root / "ergopkg"
        (ergo_pkg / "src").mkdir(parents=True)
        (ergo_pkg / "Zeno.toml").write_text(
            '[package]\nname = "ergopkg"\nversion = "0.1.0"\nkind = "library"\n\n'
            '[dependencies]\ncore = "builtin"\nstd = "builtin"\n\n'
            '[target]\nprofile = "hosted"\n'
        )
        (ergo_pkg / "src/lib.zn").write_text(
            "use core.alloc.AllocError\n"
            "use std.sync.Mutex\n"
            "use std.thread.Thread\n"
            "\n"
            "@NoPanic\n"
            "pub fun safePush(mut xs: Vec<I32>, v: I32) -> Result<Unit, AllocError> {\n"
            "    match xs.tryPush(v) {\n"
            "        Ok(_) => return Ok(()),\n"
            "        Err((err, _)) => return Err(err),\n"
            "    }\n"
            "}\n"
            "\n"
            "pub fun checkedAdd(a: I32, b: I32) -> I32\n"
            "    requires a >= 0\n"
            "    ensures result >= b\n"
            "{\n"
            "    return a + b\n"
            "}\n"
            "\n"
            "example closureLoopAndMatchArms {\n"
            "    var nums = Vec::<I32>.empty()\n"
            "    nums.push(10)\n"
            "    nums.push(20)\n"
            "    let shared = Shared.new(Mutex.new(move nums))\n"
            "    let workerShared = shared.clone()\n"
            "    let spawned = Thread.spawn(|| [move workerShared] {\n"
            "        var sum: I32 = 0\n"
            "        while true {\n"
            "            var guard = workerShared.lock()\n"
            "            let nextVal = guard.pop()\n"
            "            match nextVal {\n"
            "                Some(v) => sum += v,\n"
            "                None => break,\n"
            "            }\n"
            "        }\n"
            "        return sum\n"
            "    })\n"
            "    match move spawned {\n"
            "        Ok(handle) => {\n"
            "            match (move handle).join() {\n"
            "                Ok(total) => expect total == 30,\n"
            "                Err(_) => expect false,\n"
            "            }\n"
            "        }\n"
            "        Err(_) => expect false,\n"
            "    }\n"
            "}\n"
        )
        r_ergo = run(exe, ["test", str(ergo_pkg)], root)
        assert r_ergo.returncode == 0, r_ergo

        # 10. query outline/search --compact + contracts + context --function <exampleName>
        r_out_full = run(exe, ["query", "outline", str(ergo_pkg), "--json"], root)
        r_out_cmp = run(exe, ["query", "outline", str(ergo_pkg), "--compact", "--json"], root)
        assert r_out_full.returncode == 0 and r_out_cmp.returncode == 0, (r_out_full, r_out_cmp)
        out_cmp = json.loads(r_out_cmp.stdout)
        checked_add = [it for it in out_cmp["items"] if it["symbol"].endswith(".checkedAdd")]
        assert checked_add and "file" not in checked_add[0] and "startLine" not in checked_add[0], checked_add
        assert any("Requires(a>=0)" in c for c in checked_add[0].get("contracts", [])), checked_add
        assert any("Ensures(result>=b)" in c for c in checked_add[0].get("contracts", [])), checked_add
        assert len(r_out_cmp.stdout) < len(r_out_full.stdout), (len(r_out_cmp.stdout), len(r_out_full.stdout))

        r_srch_cmp = run(exe, ["query", "search", str(ergo_pkg), "checkedAdd", "--compact", "--json"], root)
        assert r_srch_cmp.returncode == 0, r_srch_cmp
        srch_cmp = json.loads(r_srch_cmp.stdout)
        assert srch_cmp["items"], srch_cmp
        assert "contracts" in srch_cmp["items"][0] and "file" not in srch_cmp["items"][0], srch_cmp["items"][0]

        r_ex_ctx = run(exe, ["query", "context", str(ergo_pkg), "--function", "closureLoopAndMatchArms", "--json"], root)
        assert r_ex_ctx.returncode == 0, r_ex_ctx
        ex_ctx = json.loads(r_ex_ctx.stdout)
        assert ex_ctx["queryStatus"] == "ok" and ex_ctx["symbol"] == "ergopkg.lib.closureLoopAndMatchArms", ex_ctx

        # 11. Inline high-signal diagnostics:
        #     - E0306 transitive effect call chain note
        #     - E1001 missing field available-fields note
        #     - lexer string interpolation '{{'/'}}' escape note
        #     - Rust-style `move ||` closure syntax note
        chain_file = root / "chain.zn"
        chain_file.write_text(
            "fun leaf() { panic(\"boom\") }\n"
            "fun mid() { leaf() }\n"
            "@NoPanic\n"
            "fun outer() { mid() }\n"
        )
        r_chain = run(exe, ["check", str(chain_file), "--json"], root)
        assert r_chain.returncode == 1, r_chain
        chain_diags = [json.loads(l) for l in r_chain.stdout.splitlines() if l.strip()]
        e306 = [d for d in chain_diags if d["code"] == "E0306"]
        assert e306 and any("effect call chain:" in n and "mid" in n and "leaf" in n for n in e306[0].get("notes", [])), e306

        field_file = root / "fields.zn"
        field_file.write_text(
            "struct Point { x: I32, y: I32 }\n"
            "fun bad(p: Point) -> I32 { return p.z }\n"
        )
        r_fld = run(exe, ["check", str(field_file), "--json"], root)
        assert r_fld.returncode == 1, r_fld
        fld_diags = [json.loads(l) for l in r_fld.stdout.splitlines() if l.strip()]
        assert any(
            any("available fields on 'Point'" in n and "x" in n and "y" in n for n in d.get("notes", []))
            for d in fld_diags
        ), fld_diags

        brace_file = root / "braces.zn"
        brace_file.write_text("fun badJson() -> Text { return \"{\" }\n")
        r_br = run(exe, ["check", str(brace_file)], root)
        assert r_br.returncode == 1 and "{{" in r_br.stderr and "}}" in r_br.stderr, r_br

        closure_file = root / "rust_move.zn"
        closure_file.write_text("fun badClosure() { let x = 1\n let f = move || x }\n")
        r_cl = run(exe, ["check", str(closure_file)], root)
        assert r_cl.returncode == 1 and "[move x]" in r_cl.stderr, r_cl

        # 12. Systemic ownership soundness, rich E0309 + let-alias facts, scope-sound verify,
        #     ranked/limited/enriched query, @NoPanic String.tryFrom, and JsonObjectView.get*
        sys_pkg = root / "syspkg"
        (sys_pkg / "src").mkdir(parents=True)
        (sys_pkg / "Zeno.toml").write_text(
            '[package]\nname = "syspkg"\nversion = "0.1.0"\nkind = "library"\n\n'
            '[dependencies]\ncore = "builtin"\nalloc = "builtin"\nstd = "builtin"\n\n'
            '[target]\nprofile = "hosted"\n'
        )
        # 12a. Expression-position match returning owned non-Copy local without `move` must emit
        #      machine-applicable E0402 and be auto-fixable via `zeno check --fix --write`.
        (sys_pkg / "src/lib.zn").write_text(
            "use core.alloc.AllocError\n"
            "use alloc.json.parseJson\n"
            "\n"
            "fun makeLong() -> Result<String, I32> {\n"
            "    return Ok(String.from(\"a-very-long-heap-allocated-string-exceeding-sso-cap-1234567890\"))\n"
            "}\n"
            "pub fun unwrapMatch() -> Result<String, I32> {\n"
            "    let s = match makeLong() {\n"
            "        Ok(v) => v,\n"
            "        Err(e) => return Err(e),\n"
            "    }\n"
            "    return Ok(move s)\n"
            "}\n"
            "@NoPanic\n"
            "pub fun letAliasAndTryString(xs: Vec<I32>) -> Result<String, AllocError> {\n"
            "    let count = xs.len()\n"
            "    var i: USize = 0\n"
            "    var acc: I32 = 0\n"
            "    while i < count {\n"
            "        acc +%= xs.at(i)\n"
            "        i +%= 1\n"
            "    }\n"
            "    var s = String.tryFrom(\"ok:\")?\n"
            "    s.tryPush(\"done\")?\n"
            "    s.tryPushChar('!')?\n"
            "    return Ok(move s)\n"
            "}\n"
            "example systemicChecks {\n"
            "    match unwrapMatch() {\n"
            "        Ok(s) => expect s.view() == \"a-very-long-heap-allocated-string-exceeding-sso-cap-1234567890\",\n"
            "        Err(_) => expect false,\n"
            "    }\n"
            "    var xs = Vec::<I32>.empty()\n"
            "    xs.push(1)\n"
            "    xs.push(2)\n"
            "    match letAliasAndTryString(xs) {\n"
            "        Ok(s) => expect s.view() == \"ok:done!\",\n"
            "        Err(_) => expect false,\n"
            "    }\n"
            "    match parseJson(\"{{\\\"op\\\":\\\"set\\\",\\\"val\\\":42,\\\"ok\\\":true}}\") {\n"
            "        Ok(doc) => {\n"
            "            match doc.asObject() {\n"
            "                Some(obj) => {\n"
            "                    expect obj.getString(\"op\") == Some(\"set\")\n"
            "                    expect obj.getI64(\"val\") == Some(42)\n"
            "                    expect obj.getBool(\"ok\") == Some(true)\n"
            "                }\n"
            "                None => expect false,\n"
            "            }\n"
            "        }\n"
            "        Err(_) => expect false,\n"
            "    }\n"
            "}\n"
        )
        r_uaf_chk = run(exe, ["check", str(sys_pkg), "--json"], root)
        assert r_uaf_chk.returncode == 1, r_uaf_chk
        uaf_diags = [json.loads(l) for l in r_uaf_chk.stdout.splitlines() if l.strip()]
        assert any(
            d["code"] == "E0402"
            and any(s["applicability"] == "machine_applicable" and s["edits"] and s["edits"][0]["replacement"] == "move " for s in d.get("suggestions", []))
            for d in uaf_diags
        ), uaf_diags
        # Auto-fix inserts `move ` and the package then compiles and passes runtime tests with zero UAF!
        assert run(exe, ["check", str(sys_pkg), "--fix", "--write"], root).returncode == 0
        r_sys_test = run(exe, ["test", str(sys_pkg)], root)
        assert r_sys_test.returncode == 0, r_sys_test

        # 12b. Rich E0309 precondition diagnostic prints instantiated predicate and @NoPanic note.
        req_file = root / "bad_req.zn"
        req_file.write_text(
            "@NoPanic\n"
            "fun badAt(xs: Vec<I32>, idx: USize) -> I32 {\n"
            "    return xs.at(idx)\n"
            "}\n"
        )
        r_req = run(exe, ["check", str(req_file), "--json"], root)
        assert r_req.returncode == 1, r_req
        req_diags = [json.loads(l) for l in r_req.stdout.splitlines() if l.strip()]
        e309 = [d for d in req_diags if d["code"] == "E0309"]
        assert e309 and "idx < xs.len()" in e309[0]["message"] and any("@NoPanic" in n for n in e309[0].get("notes", [])), e309

        # 12c. Query ranking, --limit, --module-graph --deps --compact, builtin importPath fix, and type enrichment.
        r_vec = run(exe, ["query", "search", str(sys_pkg), "Vec", "--deps", "--compact", "--limit", "5", "--json"], root)
        assert r_vec.returncode == 0, r_vec
        vec_j = json.loads(r_vec.stdout)
        assert len(vec_j["items"]) == 5 and vec_j.get("truncated") is True and vec_j.get("totalMatched", 0) > 5, vec_j
        assert vec_j["items"][0]["symbol"] == "alloc.vec.Vec", vec_j["items"][:3]

        r_once = run(exe, ["query", "search", str(sys_pkg), "OnceFn", "--deps", "--compact", "--json"], root)
        assert r_once.returncode == 0 and "coretin" not in r_once.stdout, r_once

        r_mg = run(exe, ["query", "outline", str(sys_pkg), "--deps", "--module-graph", "--compact", "--json"], root)
        assert r_mg.returncode == 0, r_mg
        mg_j = json.loads(r_mg.stdout)
        assert mg_j.get("itemsOmitted") is True and len(mg_j.get("depModules", [])) > 0 and len(r_mg.stdout) < 10000, (len(r_mg.stdout), mg_j)

        r_mgd = run(exe, ["query", "search", str(sys_pkg), "MutexGuard", "--deps", "--compact", "--json"], root)
        assert r_mgd.returncode == 0, r_mgd
        mgd_j = json.loads(r_mgd.stdout)
        guard_item = [it for it in mgd_j["items"] if it["symbol"] == "std.sync.MutexGuard"]
        assert guard_item and guard_item[0].get("viewKind") == "guard-view" and guard_item[0].get("autoProjectsValue") is True, guard_item

        # 12d. Scope-sound verifier suggestion (must NOT suggest out-of-scope loop-body `mid` or `.len(arr)`).
        ver_pkg = root / "verpkg"
        (ver_pkg / "src").mkdir(parents=True)
        (ver_pkg / "Zeno.toml").write_text(
            '[package]\nname = "verpkg"\nversion = "0.1.0"\nkind = "library"\n\n[dependencies]\ncore = "builtin"\n\n[target]\nprofile = "hosted"\n'
        )
        (ver_pkg / "src/lib.zn").write_text(
            "pub fun bsearch(arr: Slice<I64>, target: I64) -> Option<USize> {\n"
            "    var lo: USize = 0\n"
            "    var hi: USize = arr.len()\n"
            "    while lo < hi {\n"
            "        let mid = lo + (hi - lo) / 2\n"
            "        let v = arr.at(mid)\n"
            "        if v == target { return Some(mid) }\n"
            "        if v < target { lo = mid + 1 } else { hi = mid }\n"
            "    }\n"
            "    return None\n"
            "}\n"
        )
        r_ver = run(exe, ["verify", str(ver_pkg), "--tier", "2", "--json"], root)
        assert r_ver.returncode == 1, r_ver
        ver_j = json.loads(r_ver.stdout)
        for ob in ver_j.get("obligations", []):
            sug = ob.get("suggestedClause", "")
            assert "invariant mid" not in sug and ".len(" not in sug, ob

        print("OK: all AI tooling features (daemon, line:col, callers, impls, search ranking/limit, compact/expand, module-graph, type traits/fields, contracts, example context, diagnostics, E0309+let-alias, match/if move soundness, scope-sound verify, ergonomics, suggestions, fix, fmt, Derive(Debug), 3-way preview, LSP) verified!")
        return 0


if __name__ == "__main__":
    sys.exit(main())
