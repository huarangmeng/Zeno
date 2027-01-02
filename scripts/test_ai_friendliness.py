#!/usr/bin/env python3
"""Deterministic CI gate for Zeno AI-friendliness invariants (zero LLM cost).

Verifies four objective, blind-agent-derived dimensions:
  D1. Simplified external API (`zeno query show`) & payload/ranking budgets
  D2. CLI surface consistency (`context <pos>`, `callers/impls --compact`, `check --fix`, `fmt --check`)
  D3. Self-explaining diagnostic battery (14 top blind-agent failure modes -> MTRE <= 1.0)
  D4. Zero-friction ergonomics & stdlib @NoPanic / JSON API honesty
"""

import argparse
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path


def run(exe: Path, args: list[str], cwd: Path, timeout: int = 120) -> subprocess.CompletedProcess:
    env = dict(os.environ)
    env["ZENO_DAEMON_NESTED"] = "1"
    return subprocess.run(
        [str(exe), *args],
        cwd=str(cwd),
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=timeout,
        env=env,
    )


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path, required=True)
    exe = parser.parse_args().compiler.resolve()

    with tempfile.TemporaryDirectory(prefix="zeno-ai-gate-") as tmp:
        root = Path(tmp)
        pkg = root / "gatepkg"
        (pkg / "src").mkdir(parents=True)
        (pkg / "Zeno.toml").write_text(
            '[package]\nname = "gatepkg"\nversion = "0.1.0"\nkind = "library"\n\n'
            '[dependencies]\ncore = "builtin"\nalloc = "builtin"\nstd = "builtin"\n\n'
            '[target]\nprofile = "hosted"\n',
            encoding="utf-8",
        )
        (pkg / "src/lib.zn").write_text(
            "use core.alloc.AllocError\n"
            "use alloc.json.parseJson\n"
            "use std.sync.Mutex\n"
            "use std.thread.Thread\n"
            "\n"
            "pub struct Item { pub name: String, pub score: I64 }\n"
            "\n"
            "@NoPanic\n"
            "pub fun safePipeline(mut xs: Vec<I32>, label: Text) -> Result<String, AllocError> {\n"
            "    match xs.tryPush(7) {\n"
            "        Ok(_) => {}\n"
            "        Err((err, _)) => return Err(err),\n"
            "    }\n"
            "    let count = xs.len()\n"
            "    var i: USize = 0\n"
            "    var total: I32 = 0\n"
            "    while i < count {\n"
            "        total +%= xs.at(i)\n"
            "        i +%= 1\n"
            "    }\n"
            "    var out = String.tryFrom(label)?\n"
            "    out.tryPush(\":ok\")?\n"
            "    out.tryPushChar('!')?\n"
            "    return Ok(move out)\n"
            "}\n"
            "\n"
            "example gateErgonomics {\n"
            "    var xs = Vec::<I32>.empty()\n"
            "    match safePipeline(mut xs, \"run\") {\n"
            "        Ok(s) => expect s.view() == \"run:ok!\",\n"
            "        Err(_) => expect false,\n"
            "    }\n"
            "    match parseJson(\"{{\\\"op\\\":\\\"set\\\",\\\"val\\\":99,\\\"ok\\\":true}}\") {\n"
            "        Ok(doc) => {\n"
            "            match doc.asObject() {\n"
            "                Some(obj) => {\n"
            "                    expect obj.getString(\"op\") == Some(\"set\")\n"
            "                    expect obj.getI64(\"val\") == Some(99)\n"
            "                    expect obj.getBool(\"ok\") == Some(true)\n"
            "                }\n"
            "                None => expect false,\n"
            "            }\n"
            "        }\n"
            "        Err(_) => expect false,\n"
            "    }\n"
            "    var nums = Vec::<I32>.empty()\n"
            "    nums.push(10)\n"
            "    nums.push(32)\n"
            "    let shared = Shared.new(Mutex.new(move nums))\n"
            "    let worker = shared.clone()\n"
            "    match Thread.spawn(|| [move worker] {\n"
            "        var sum: I32 = 0\n"
            "        while true {\n"
            "            var guard = worker.lock()\n"
            "            let next = guard.pop()\n"
            "            match next {\n"
            "                Some(v) => sum += v,\n"
            "                None => break,\n"
            "            }\n"
            "        }\n"
            "        return sum\n"
            "    }) {\n"
            "        Ok(h) => {\n"
            "            match (move h).join() {\n"
            "                Ok(total) => expect total == 42,\n"
            "                Err(_) => expect false,\n"
            "            }\n"
            "        }\n"
            "        Err(_) => expect false,\n"
            "    }\n"
            "}\n"
        )

        # ------------------------------------------------------------------
        # D1: Unified `zeno query show` + payload & relevance budgets
        # ------------------------------------------------------------------
        r_show_mod = run(exe, ["query", "show", str(pkg), "alloc.json"], root)
        assert r_show_mod.returncode == 0, r_show_mod
        show_mod = json.loads(r_show_mod.stdout)
        assert show_mod["tool"] == "zeno-show" and show_mod["matchKind"] == "module", show_mod
        assert len(r_show_mod.stdout) < 40000, f"show alloc.json too large: {len(r_show_mod.stdout)}"
        assert "Debug.debug" not in r_show_mod.stdout, "boilerplate leaked into query show"
        type_syms = {t["symbol"]: t for t in show_mod["types"]}
        assert "alloc.json.JsonObjectView" in type_syms, list(type_syms)
        jv_methods = {m["name"] for m in type_syms["alloc.json.JsonObjectView"]["methods"]}
        assert {"getString", "getI64", "getBool"}.issubset(jv_methods), jv_methods
        fn_syms = {f["symbol"] for f in show_mod["functions"]}
        assert "alloc.json.parseJson" in fn_syms, fn_syms

        r_show_sync = run(exe, ["query", "show", str(pkg), "std.sync"], root)
        assert r_show_sync.returncode == 0, r_show_sync
        show_sync = json.loads(r_show_sync.stdout)
        assert show_sync["matchKind"] == "module" and len(r_show_sync.stdout) < 20000, len(r_show_sync.stdout)
        sync_types = {t["symbol"]: t for t in show_sync["types"]}
        assert sync_types["std.sync.MutexGuard"].get("viewKind") == "guard-view", sync_types["std.sync.MutexGuard"]
        assert sync_types["std.sync.MutexGuard"].get("autoProjectsValue") is True, sync_types["std.sync.MutexGuard"]
        assert "Sync" in sync_types["std.sync.Condvar"].get("traits", []), sync_types["std.sync.Condvar"]

        r_show_type = run(exe, ["query", "show", str(pkg), "OrderedMap"], root)
        assert r_show_type.returncode == 0, r_show_type
        show_type = json.loads(r_show_type.stdout)
        assert show_type["matchKind"] == "type" and show_type["type"]["symbol"] == "alloc.orderedMap.OrderedMap", show_type
        assert len(r_show_type.stdout) < 12000, len(r_show_type.stdout)

        # Interface methods, trait impl methods on concrete types, and enum variant payloads
        r_show_clone = run(exe, ["query", "show", str(pkg), "core.traits.Clone"], root)
        assert r_show_clone.returncode == 0, r_show_clone
        clone_methods = {m["name"] for m in json.loads(r_show_clone.stdout)["type"].get("methods", [])}
        assert "clone" in clone_methods, r_show_clone.stdout

        r_show_iter = run(exe, ["query", "show", str(pkg), "core.traits.Iterator"], root)
        assert r_show_iter.returncode == 0, r_show_iter
        iter_methods = {m["name"] for m in json.loads(r_show_iter.stdout)["type"].get("methods", [])}
        assert "next" in iter_methods, r_show_iter.stdout

        r_show_tl = run(exe, ["query", "show", str(pkg), "TextLines"], root)
        assert r_show_tl.returncode == 0, r_show_tl
        tl_methods = json.loads(r_show_tl.stdout)["type"].get("methods", [])
        assert any(m.get("name") == "next" and m.get("trait") == "Iterator" for m in tl_methods), tl_methods

        r_show_jv = run(exe, ["query", "show", str(pkg), "JsonValue"], root)
        assert r_show_jv.returncode == 0, r_show_jv
        jv_variants = json.loads(r_show_jv.stdout)["type"].get("variants", [])
        assert "Null" in jv_variants and "Bool(Bool)" in jv_variants and any(v.startswith("Object(") for v in jv_variants), jv_variants

        r_show_res = run(exe, ["query", "show", str(pkg), "core.result.Result"], root)
        assert r_show_res.returncode == 0, r_show_res
        res_variants = json.loads(r_show_res.stdout)["type"].get("variants", [])
        assert res_variants == ["Ok(T)", "Err(E)"], res_variants

        r_show_fn = run(exe, ["query", "show", str(pkg), "Vec.tryPush"], root)
        assert r_show_fn.returncode == 0, r_show_fn
        show_fn = json.loads(r_show_fn.stdout)
        assert show_fn["matchKind"] == "function" and show_fn["function"]["symbol"] == "alloc.vec.Vec.tryPush", show_fn
        assert "NoPanic" in show_fn["function"].get("declaredEffects", []), show_fn
        assert len(r_show_fn.stdout) < 1500, len(r_show_fn.stdout)

        r_mg = run(exe, ["query", "outline", str(pkg), "--deps", "--module-graph", "--compact", "--json"], root)
        assert r_mg.returncode == 0, r_mg
        mg = json.loads(r_mg.stdout)
        assert mg.get("itemsOmitted") is True and len(mg.get("depModules", [])) > 0 and len(r_mg.stdout) < 8000, len(r_mg.stdout)

        r_vec = run(exe, ["query", "search", str(pkg), "Vec", "--deps", "--compact", "--limit", "5", "--json"], root)
        assert r_vec.returncode == 0, r_vec
        vec_j = json.loads(r_vec.stdout)
        assert vec_j["items"][0]["symbol"] == "alloc.vec.Vec" and vec_j.get("truncated") is True, vec_j

        r_js = run(exe, ["query", "search", str(pkg), "alloc.json.", "--deps", "--compact", "--limit", "15", "--json"], root)
        assert r_js.returncode == 0, r_js
        js_items = json.loads(r_js.stdout)["items"]
        assert all(not it["symbol"].endswith(".Debug.debug") for it in js_items), js_items
        print(f"  [PASS] D1 Unified API & Payload Budgets (show alloc.json={len(r_show_mod.stdout)}B, std.sync={len(r_show_sync.stdout)}B, OrderedMap={len(r_show_type.stdout)}B, Vec.tryPush={len(r_show_fn.stdout)}B, module-graph={len(r_mg.stdout)}B)")

        # ------------------------------------------------------------------
        # D2: CLI Surface Consistency
        # ------------------------------------------------------------------
        r_ctx_pos = run(exe, ["query", "context", str(pkg), "safePipeline", "--compact", "--json"], root)
        assert r_ctx_pos.returncode == 0 and json.loads(r_ctx_pos.stdout)["symbol"] == "gatepkg.lib.safePipeline", r_ctx_pos

        r_ctx_err = run(exe, ["query", "context", str(pkg), "--bogus-flag"], root)
        assert r_ctx_err.returncode == 2 and "zeno query context" in r_ctx_err.stderr, r_ctx_err

        r_cal_cmp = run(exe, ["query", "callers", str(pkg), "safePipeline", "--compact", "--json"], root)
        assert r_cal_cmp.returncode == 0, r_cal_cmp
        r_imp_cmp = run(exe, ["query", "impls", str(pkg), "Item", "--compact", "--json"], root)
        assert r_imp_cmp.returncode == 0, r_imp_cmp

        r_once = run(exe, ["query", "search", str(pkg), "OnceFn", "--deps", "--compact", "--json"], root)
        assert r_once.returncode == 0 and "coretin" not in r_once.stdout, r_once

        fmt_file = root / "badfmt.zn"
        fmt_file.write_text("fun f() -> I32 {\n return 1\n}\n")
        r_fmt_chk = run(exe, ["fmt", str(fmt_file), "--check"], root)
        assert r_fmt_chk.returncode == 1 and "--write" in r_fmt_chk.stderr, r_fmt_chk
        print("  [PASS] D2 CLI Surface Consistency (context positional/usage, callers/impls --compact, builtin importPath, fmt --check hint)")

        # ------------------------------------------------------------------
        # D3: Self-Explaining Diagnostic Battery (10 failure modes)
        # ------------------------------------------------------------------
        def check_file(name: str, src: str, json_mode: bool = False) -> subprocess.CompletedProcess:
            f = root / name
            f.write_text(src, encoding="utf-8")
            args = ["check", str(f)] + (["--json"] if json_mode else [])
            return run(exe, args, root)

        # 1. E0306 transitive call chain
        r1 = check_file("d1.zn", 'fun leaf() { panic("x") }\nfun mid() { leaf() }\n@NoPanic\nfun top() { mid() }\n', True)
        d1 = [json.loads(l) for l in r1.stdout.splitlines() if l.strip()]
        assert any(d["code"] == "E0306" and any("effect call chain:" in n and "leaf" in n for n in d.get("notes", [])) for d in d1), d1

        # 2. E0309 instantiated predicate + @NoPanic note
        r2 = check_file("d2.zn", "@NoPanic\nfun f(xs: Vec<I32>, i: USize) -> I32 { return xs.at(i) }\n", True)
        d2 = [json.loads(l) for l in r2.stdout.splitlines() if l.strip()]
        assert any(d["code"] == "E0309" and "i < xs.len()" in d["message"] and any("@NoPanic" in n for n in d.get("notes", [])) for d in d2), d2

        # 3. E0402 expression-position match UAF guard + dry-run --write notice + auto-fix
        uaf_pkg = root / "uafpkg"
        (uaf_pkg / "src").mkdir(parents=True)
        (uaf_pkg / "Zeno.toml").write_text('[package]\nname = "uafpkg"\nversion = "0.1.0"\nkind = "library"\n\n[dependencies]\ncore = "builtin"\nalloc = "builtin"\n\n[target]\nprofile = "hosted"\n')
        (uaf_pkg / "src/lib.zn").write_text(
            'fun mk() -> Result<String, I32> { return Ok(String.from("a-long-heap-string-exceeding-inline-sso-capacity-1234567890")) }\n'
            'pub fun unwrap() -> Result<String, I32> {\n'
            '    let s = match mk() {\n'
            '        Ok(v) => v,\n'
            '        Err(e) => return Err(e),\n'
            '    }\n'
            '    return Ok(move s)\n'
            '}\n'
            'example noUaf {\n'
            '    match unwrap() {\n'
            '        Ok(s) => expect s.view() == "a-long-heap-string-exceeding-inline-sso-capacity-1234567890",\n'
            '        Err(_) => expect false,\n'
            '    }\n'
            '}\n'
        )
        r3_dry = run(exe, ["check", str(uaf_pkg), "--fix"], root)
        assert r3_dry.returncode == 0 and "--write" in r3_dry.stderr, r3_dry
        assert run(exe, ["check", str(uaf_pkg), "--fix", "--write"], root).returncode == 0
        assert run(exe, ["test", str(uaf_pkg)], root).returncode == 0

        # 4. E1001 available fields
        r4 = check_file("d4.zn", "struct Pt { x: I32, y: I32 }\nfun f(p: Pt) -> I32 { return p.z }\n", True)
        d4 = [json.loads(l) for l in r4.stdout.splitlines() if l.strip()]
        assert any(any("available fields on 'Pt'" in n for n in d.get("notes", [])) for d in d4), d4

        # 5-13. Lexer/Parser/Ownership migration hints
        assert "{{" in check_file("d5.zn", 'fun f() -> Text { return "{" }\n').stderr
        assert "{{" in check_file("d5b.zn", 'fun f() -> Text { return "{\\"k\\":1}" }\n').stderr
        assert "{{" in check_file("d5c.zn", 'fun f() -> Text { return "\\{\\"k\\":1\\}" }\n').stderr
        assert "[move x]" in check_file("d6.zn", "fun f() { let x = 1\n let g = move || x }\n").stderr
        assert "omit '-> Type'" in check_file("d7.zn", "fun f() { let g = || -> I64 { 1 } }\n").stderr
        assert "use" in check_file("d8.zn", "import std.fs\n").stderr
        assert "identifier" in check_file("d9.zn", 'example "bad" { expect true }\n').stderr
        assert "'fun'" in check_file("d11.zn", "fn f() -> I32 { return 1 }\n").stderr
        assert "'fun'" in check_file("d12.zn", "struct S {}\nimpl S { func m(self) -> I32 { return 1 } }\n").stderr
        assert "move x: T" in check_file("d13.zn", "fun take(x: String) -> String { return move x }\n").stderr

        # 14. Scope-sound verifier suggestion
        ver_pkg = root / "vergate"
        (ver_pkg / "src").mkdir(parents=True)
        (ver_pkg / "Zeno.toml").write_text(
            '[package]\nname = "vergate"\nversion = "0.1.0"\nkind = "library"\n\n[dependencies]\ncore = "builtin"\n\n[target]\nprofile = "hosted"\n',
            encoding="utf-8",
        )
        (ver_pkg / "src/lib.zn").write_text(
            "pub fun bs(arr: Slice<I64>, t: I64) -> Option<USize> {\n"
            "    var lo: USize = 0\n    var hi: USize = arr.len()\n"
            "    while lo < hi {\n        let mid = lo + (hi - lo) / 2\n"
            "        if arr.at(mid) == t { return Some(mid) }\n"
            "        if arr.at(mid) < t { lo = mid + 1 } else { hi = mid }\n"
            "    }\n    return None\n}\n",
            encoding="utf-8",
        )
        r10 = run(exe, ["verify", str(ver_pkg), "--tier", "2", "--json"], root)
        for ob in json.loads(r10.stdout).get("obligations", []):
            sug = ob.get("suggestedClause", "")
            assert "invariant mid" not in sug and ".len(" not in sug, ob
        print("  [PASS] D3 Self-Explaining Diagnostic Battery (14/14 failure modes verified)")

        # ------------------------------------------------------------------
        # D4: Zero-Friction Ergonomics & Stdlib Honesty
        # ------------------------------------------------------------------
        r_ergo = run(exe, ["test", str(pkg)], root)
        assert r_ergo.returncode == 0, r_ergo
        print("  [PASS] D4 Zero-Friction Ergonomics & Stdlib Honesty (Vec/String @NoPanic, let-alias, JsonObjectView.get*, Thread/Mutex closure)")

        print("OK: AI-Friendliness CI Gate ALL 4 DIMENSIONS PASSED!")
        return 0


if __name__ == "__main__":
    sys.exit(main())
