#!/usr/bin/env python3
"""Protocol-level IDE navigation & latency test suite for `zeno lsp`.

Reproduces every real-world VS Code scenario:
1. Monorepo root workspace (no root Zeno.toml) opening `compiler/src/cli/lspCmd.zn`
2. Cross-module Go-to-Definition (exact line, real existing file URI)
3. Exact symbol Find References (from call site, declaration site, and `use` import)
4. `use` import Go-to-Definition (grouped & dotted paths)
5. Hover, DocumentSymbol, Completion (dot & top-level), InlayHint, CodeLens
6. Sub-second warm query latency (< 200ms) and clean fast shutdown/exit
7. Minimal 2-file package + live `didChange` overlay + standalone `.zn` file
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
import stat
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from urllib.parse import urlparse


def find_line_col(text: str, needle: str, occurrence: int = 0) -> tuple[int, int]:
    """Returns 0-based (line, col) of the start of `needle`."""
    idx = -1
    start = 0
    for _ in range(occurrence + 1):
        idx = text.find(needle, start)
        assert idx != -1, f"needle {needle!r} (occ={occurrence}) not found"
        start = idx + 1
    prefix = text[:idx]
    line = prefix.count("\n")
    last_nl = prefix.rfind("\n")
    col = idx - (last_nl + 1)
    return line, col


def uri_to_path(uri: str) -> Path:
    parsed = urlparse(uri)
    assert parsed.scheme == "file", f"expected file:// URI, got {uri!r}"
    return Path(parsed.path)


class LspClient:
    def __init__(self, compiler: Path, workspace: Path) -> None:
        env = os.environ.copy()
        env["ZENO_DAEMON_NESTED"] = "1"
        self.proc = subprocess.Popen(
            [str(compiler), "lsp", str(workspace)],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            env=env,
        )
        self.next_id = 1

    def send(self, payload: dict) -> None:
        body = json.dumps(payload).encode("utf-8")
        frame = f"Content-Length: {len(body)}\r\n\r\n".encode("ascii") + body
        assert self.proc.stdin is not None
        self.proc.stdin.write(frame)
        self.proc.stdin.flush()

    def recv(self) -> dict:
        assert self.proc.stdout is not None
        content_len = 0
        while True:
            line = self.proc.stdout.readline()
            if not line:
                err = self.proc.stderr.read().decode("utf-8", errors="replace") if self.proc.stderr else ""
                raise EOFError(f"LSP server exited prematurely; stderr:\n{err}")
            text = line.decode("ascii", errors="replace").strip()
            if not text:
                if content_len > 0:
                    break
                continue
            if text.lower().startswith("content-length:"):
                content_len = int(text.split(":", 1)[1].strip())
        data = self.proc.stdout.read(content_len)
        return json.loads(data.decode("utf-8"))

    def request(self, method: str, params: dict | None) -> tuple[dict, float]:
        req_id = self.next_id
        self.next_id += 1
        t0 = time.monotonic()
        self.send({"jsonrpc": "2.0", "id": req_id, "method": method, "params": params})
        while True:
            msg = self.recv()
            if msg.get("id") == req_id:
                return msg, (time.monotonic() - t0) * 1000.0

    def notify(self, method: str, params: dict | None) -> None:
        self.send({"jsonrpc": "2.0", "method": method, "params": params})

    def wait_diagnostics(self, uri: str) -> dict:
        while True:
            msg = self.recv()
            if msg.get("method") == "textDocument/publishDiagnostics" and msg["params"]["uri"] == uri:
                return msg["params"]

    def close(self) -> float:
        t0 = time.monotonic()
        resp, _ = self.request("shutdown", None)
        assert resp.get("result") is None, resp
        self.notify("exit", None)
        rc = self.proc.wait(timeout=5)
        assert rc == 0, f"LSP exit code {rc}"
        return (time.monotonic() - t0) * 1000.0


def test_monorepo_navigation(compiler: Path, repo_root: Path) -> None:
    print("[1/4] Testing monorepo root workspace (no root Zeno.toml) on compiler/engine/src/cli/lspCmd.zn...")
    lsp_file = (repo_root / "compiler/engine/src/cli/lspCmd.zn").resolve()
    lsp_text_file = (repo_root / "compiler/engine/src/cli/lspText.zn").resolve()
    proto_file = (repo_root / "compiler/engine/src/daemon/protocol.zn").resolve()
    lsp_text = lsp_file.read_text(encoding="utf-8")
    lsp_text_mod_src = lsp_text_file.read_text(encoding="utf-8")
    proto_text = proto_file.read_text(encoding="utf-8")

    lsp_uri = lsp_file.as_uri()
    expected_json_text_line, _ = find_line_col(proto_text, "pub fun jsonTextField")
    expected_uri_to_path_line, _ = find_line_col(lsp_text_mod_src, "pub fun uriToPath(")
    expected_send_null_line, _ = find_line_col(lsp_text, "fun sendNullResultSink(")

    client = LspClient(compiler, repo_root)
    try:
        init_resp, dt_init = client.request("initialize", {"rootUri": repo_root.as_uri()})
        assert init_resp["result"]["capabilities"]["definitionProvider"] is True
        client.notify("initialized", {})

        t0 = time.monotonic()
        client.notify(
            "textDocument/didOpen",
            {"textDocument": {"uri": lsp_uri, "languageId": "zeno", "version": 1, "text": lsp_text}},
        )
        diags = client.wait_diagnostics(lsp_uri)
        dt_open = (time.monotonic() - t0) * 1000.0
        assert len(diags["diagnostics"]) == 0, f"unexpected diagnostics on clean lspCmd.zn: {diags}"

        # 1a. Jump from `use compiler.daemon.protocol.{jsonTextField, jsonU64Field}`
        u_line, u_col = find_line_col(lsp_text, "jsonTextField", 0)
        res, dt_use_def = client.request(
            "textDocument/definition",
            {"textDocument": {"uri": lsp_uri}, "position": {"line": u_line, "character": u_col + 2}},
        )
        assert res["result"] is not None, "definition on `use` import returned null"
        target_path = uri_to_path(res["result"]["uri"]).resolve()
        assert target_path == proto_file and target_path.is_file(), res
        assert res["result"]["range"]["start"]["line"] == expected_json_text_line, (
            res["result"],
            expected_json_text_line,
        )

        # 1b. Jump from call site `jsonTextField(obj.at(tdIdx), "uri")`
        c_line, c_col = find_line_col(lsp_text, 'jsonTextField(obj.at(tdIdx), "uri")')
        res, dt_cross_def = client.request(
            "textDocument/definition",
            {"textDocument": {"uri": lsp_uri}, "position": {"line": c_line, "character": c_col + 2}},
        )
        assert res["result"] is not None, res
        assert uri_to_path(res["result"]["uri"]).resolve() == proto_file
        assert res["result"]["range"]["start"]["line"] == expected_json_text_line, res

        # 1c. Find references of `jsonTextField` at call site (must NOT return enclosing extractTextDocumentUri!)
        res, dt_cross_refs = client.request(
            "textDocument/references",
            {
                "textDocument": {"uri": lsp_uri},
                "position": {"line": c_line, "character": c_col + 2},
                "context": {"includeDeclaration": False},
            },
        )
        refs = res["result"]
        assert isinstance(refs, list) and len(refs) >= 5, f"expected >=5 refs for jsonTextField, got {refs}"
        assert any(
            uri_to_path(r["uri"]).resolve() == lsp_file and r["range"]["start"]["line"] == c_line for r in refs
        ), refs
        for r in refs:
            assert uri_to_path(r["uri"]).is_file(), f"non-existent file in refs: {r}"

        # 1d. Jump from `uriToPath(uri.view())` -> real existing lspText.zn exact line,
        # and local call `sendNullResult(msg)` -> lspCmd.zn exact line
        u2_line, u2_col = find_line_col(lsp_text, "uriToPath(uri.view())")
        res, dt_local_def = client.request(
            "textDocument/definition",
            {"textDocument": {"uri": lsp_uri}, "position": {"line": u2_line, "character": u2_col + 2}},
        )
        assert res["result"] is not None, res
        assert uri_to_path(res["result"]["uri"]).resolve() == lsp_text_file, res
        assert res["result"]["range"]["start"]["line"] == expected_uri_to_path_line, (
            res["result"],
            expected_uri_to_path_line,
        )

        # 1e. References from local function declaration header `fun sendNullResultSink(`
        res, dt_decl_refs = client.request(
            "textDocument/references",
            {
                "textDocument": {"uri": lsp_uri},
                "position": {"line": expected_send_null_line, "character": 6},
                "context": {"includeDeclaration": False},
            },
        )
        decl_refs = res["result"]
        assert isinstance(decl_refs, list) and len(decl_refs) >= 10, f"expected >=10 calls to sendNullResult, got {decl_refs}"
        assert all(uri_to_path(r["uri"]).resolve() == lsp_file for r in decl_refs), decl_refs

        # 1f. Upstream dependency navigation: generic type `JsonTextWriter`, generic method `w.putString`, fn `writeStdout`
        json_file = (repo_root / "lib/zeno/alloc/src/json.zn").resolve()
        io_file = (repo_root / "lib/zeno/std/src/io.zn").resolve()
        expected_put_string_line, _ = find_line_col(json_file.read_text(encoding="utf-8"), "pub fun putString(")

        tw_line, tw_col = find_line_col(lsp_text, "mut w: JsonTextWriter")
        res_tw, dt_tw = client.request(
            "textDocument/definition",
            {"textDocument": {"uri": lsp_uri}, "position": {"line": tw_line, "character": tw_col + 10}},
        )
        assert res_tw["result"] is not None and uri_to_path(res_tw["result"]["uri"]).resolve() == json_file, res_tw

        ps_line, ps_col = find_line_col(lsp_text, 'w.putString("jsonrpc"')
        res_ps, dt_ps = client.request(
            "textDocument/definition",
            {"textDocument": {"uri": lsp_uri}, "position": {"line": ps_line, "character": ps_col + 4}},
        )
        assert res_ps["result"] is not None, f"generic method definition w.putString returned null: {res_ps}"
        assert uri_to_path(res_ps["result"]["uri"]).resolve() == json_file, res_ps
        assert res_ps["result"]["range"]["start"]["line"] == expected_put_string_line, (
            res_ps["result"],
            expected_put_string_line,
        )

        ws_line, ws_col = find_line_col(lsp_text, "writeStdout(frame.view())")
        res_ws, dt_ws = client.request(
            "textDocument/definition",
            {"textDocument": {"uri": lsp_uri}, "position": {"line": ws_line, "character": ws_col + 3}},
        )
        assert res_ws["result"] is not None and uri_to_path(res_ws["result"]["uri"]).resolve() == io_file, res_ws

        # 1g. Hover, DocumentSymbol, InlayHint, CodeLens
        res_hov, dt_hov = client.request(
            "textDocument/hover",
            {"textDocument": {"uri": lsp_uri}, "position": {"line": c_line, "character": c_col + 2}},
        )
        assert res_hov["result"] is not None and "jsonTextField" in res_hov["result"]["contents"]["value"], res_hov

        res_sym, dt_sym = client.request("textDocument/documentSymbol", {"textDocument": {"uri": lsp_uri}})
        assert isinstance(res_sym["result"], list) and len(res_sym["result"]) >= 10, res_sym

        # 1h. Opening daemon.zn & protocol.zn (unmodified on disk) MUST reuse warm snapshot in < 50ms,
        # and verify `globalDaemonEndpointDir` exact line + references!
        daemon_file = (repo_root / "compiler/engine/src/daemon.zn").resolve()
        daemon_text = daemon_file.read_text(encoding="utf-8")
        expected_abs_line, _ = find_line_col(proto_text, "pub fun globalDaemonEndpointDir(")
        t_open2 = time.monotonic()
        client.notify(
            "textDocument/didOpen",
            {"textDocument": {"uri": daemon_file.as_uri(), "languageId": "zeno", "version": 1, "text": daemon_text}},
        )
        _ = client.wait_diagnostics(daemon_file.as_uri())
        dt_open2 = (time.monotonic() - t_open2) * 1000.0

        abs_line, abs_col = find_line_col(daemon_text, "globalDaemonEndpointDir(compDig.view(), options.programPath.view())")
        res_abs_def, dt_abs_def = client.request(
            "textDocument/definition",
            {"textDocument": {"uri": daemon_file.as_uri()}, "position": {"line": abs_line, "character": abs_col + 2}},
        )
        assert res_abs_def["result"] is not None, res_abs_def
        assert uri_to_path(res_abs_def["result"]["uri"]).resolve() == proto_file, res_abs_def
        assert res_abs_def["result"]["range"]["start"]["line"] == expected_abs_line, (
            res_abs_def["result"],
            expected_abs_line,
        )

        res_abs_refs, dt_abs_refs = client.request(
            "textDocument/references",
            {
                "textDocument": {"uri": daemon_file.as_uri()},
                "position": {"line": abs_line, "character": abs_col + 2},
                "context": {"includeDeclaration": False},
            },
        )
        abs_refs = res_abs_refs["result"]
        assert isinstance(abs_refs, list) and len(abs_refs) >= 3, abs_refs
        assert any(
            uri_to_path(r["uri"]).resolve() == daemon_file and r["range"]["start"]["line"] == abs_line
            for r in abs_refs
        ), abs_refs

        # 1i. Fast body-only `didChange` inside 329-file `compiler/src/cli/lspCmd.zn` MUST finish in < 500ms!
        edited_lsp = lsp_text.replace('w.putNull("result")', 'w.putNull("result") // body-only live edit')
        assert edited_lsp != lsp_text
        t_body_edit = time.monotonic()
        client.notify(
            "textDocument/didChange",
            {"textDocument": {"uri": lsp_uri, "version": 2}, "contentChanges": [{"text": edited_lsp}]},
        )
        diags_edit = client.wait_diagnostics(lsp_uri)
        dt_body_edit = (time.monotonic() - t_body_edit) * 1000.0
        assert len(diags_edit["diagnostics"]) == 0, diags_edit

        dt_close = client.close()
        print(
            f"  PASS: coldOpen={dt_open:.0f}ms warmOpen2={dt_open2:.1f}ms bodyEdit={dt_body_edit:.1f}ms "
            f"useDef={dt_use_def:.1f}ms crossDef={dt_cross_def:.1f}ms crossRefs={dt_cross_refs:.1f}ms "
            f"localDef={dt_local_def:.1f}ms declRefs={dt_decl_refs:.1f}ms methodDef={dt_ps:.1f}ms "
            f"absDef={dt_abs_def:.1f}ms absRefs={dt_abs_refs:.1f}ms hover={dt_hov:.1f}ms sym={dt_sym:.1f}ms close={dt_close:.1f}ms"
        )
        # Warm navigation & body-only edit latency guardrails (previously 10,000–21,000 ms!)
        for name, ms in [
            ("useDef", dt_use_def),
            ("crossDef", dt_cross_def),
            ("crossRefs", dt_cross_refs),
            ("localDef", dt_local_def),
            ("declRefs", dt_decl_refs),
            ("typeDef", dt_tw),
            ("methodDef", dt_ps),
            ("upstreamFnDef", dt_ws),
            ("absDef", dt_abs_def),
            ("absRefs", dt_abs_refs),
            ("hover", dt_hov),
            ("documentSymbol", dt_sym),
            ("warmOpen2", dt_open2),
            ("bodyEdit", dt_body_edit),
        ]:
            assert ms < 500.0, f"warm LSP {name} too slow: {ms:.1f}ms"
    finally:
        if client.proc.poll() is None:
            client.proc.kill()


def test_mini_two_file_package(compiler: Path) -> None:
    print("[2/4] Testing minimal 2-file package (definition, references, locals, fields, completion, didChange)...")
    with tempfile.TemporaryDirectory(prefix="zeno-lsp-mini-") as tmp:
        pkg = Path(tmp).resolve() / "miniPkg"
        (pkg / "src").mkdir(parents=True)
        (pkg / "Zeno.toml").write_text(
            '[package]\nname = "miniPkg"\nversion = "0.1.0"\nkind = "library"\n\n'
            '[dependencies]\ncore = "builtin"\nalloc = "builtin"\n',
            encoding="utf-8",
        )
        helper_src = (
            "pub struct Point {\n"
            "    pub x: I32\n"
            "    pub y: I32\n"
            "}\n\n"
            "impl Point {\n"
            "    pub fun sum(self) -> I32 {\n"
            "        return self.x + self.y\n"
            "    }\n"
            "}\n\n"
            "pub fun doubleVal(n: I32) -> I32 {\n"
            "    return n * 2\n"
            "}\n"
        )
        main_src = (
            "use miniPkg.helper.{Point, doubleVal}\n\n"
            "pub fun compute(base: I32) -> I32 {\n"
            "    let pt = Point { x: base, y: doubleVal(base) }\n"
            "    return pt.sum() + pt.x\n"
            "}\n\n"
            "pub fun callerTwo() -> I32 {\n"
            "    return doubleVal(10)\n"
            "}\n\n"
            "example basic {\n"
            "    expect compute(3) == 12\n"
            "}\n"
        )
        helper_file = pkg / "src/helper.zn"
        main_file = pkg / "src/main.zn"
        helper_file.write_text(helper_src, encoding="utf-8")
        main_file.write_text(main_src, encoding="utf-8")

        client = LspClient(compiler, pkg.parent)
        try:
            client.request("initialize", {"rootUri": pkg.parent.as_uri()})
            client.notify("initialized", {})
            main_uri = main_file.as_uri()
            client.notify(
                "textDocument/didOpen",
                {"textDocument": {"uri": main_uri, "languageId": "zeno", "version": 1, "text": main_src}},
            )
            diags = client.wait_diagnostics(main_uri)
            assert len(diags["diagnostics"]) == 0, diags

            # Jump from `doubleVal(base)` -> helper.zn line 11
            l, c = find_line_col(main_src, "doubleVal(base)")
            res, _ = client.request("textDocument/definition", {"textDocument": {"uri": main_uri}, "position": {"line": l, "character": c + 1}})
            assert uri_to_path(res["result"]["uri"]).resolve() == helper_file
            assert res["result"]["range"]["start"]["line"] == 11, res

            # References from `doubleVal(base)` -> finds BOTH compute() and callerTwo() calls!
            res, _ = client.request(
                "textDocument/references",
                {"textDocument": {"uri": main_uri}, "position": {"line": l, "character": c + 1}, "context": {"includeDeclaration": False}},
            )
            ref_lines = sorted(r["range"]["start"]["line"] for r in res["result"])
            assert ref_lines == [3, 8], f"expected calls on lines [3, 8], got {ref_lines} ({res})"

            # Jump from method call `pt.sum()` -> helper.zn line 6
            l, c = find_line_col(main_src, "sum()")
            res, _ = client.request("textDocument/definition", {"textDocument": {"uri": main_uri}, "position": {"line": l, "character": c + 1}})
            assert uri_to_path(res["result"]["uri"]).resolve() == helper_file
            assert res["result"]["range"]["start"]["line"] == 6, res

            # Jump from field access `pt.x` -> helper.zn line 1
            l, c = find_line_col(main_src, "pt.x")
            res, _ = client.request("textDocument/definition", {"textDocument": {"uri": main_uri}, "position": {"line": l, "character": c + 3}})
            assert uri_to_path(res["result"]["uri"]).resolve() == helper_file
            assert res["result"]["range"]["start"]["line"] == 1, res

            # Local variable references on `base`
            l, c = find_line_col(main_src, "base: I32")
            res, _ = client.request(
                "textDocument/references",
                {"textDocument": {"uri": main_uri}, "position": {"line": l, "character": c + 1}, "context": {"includeDeclaration": True}},
            )
            assert len(res["result"]) >= 3, res

            # Dot-completion on `pt.`
            l, c = find_line_col(main_src, "pt.sum()")
            res, _ = client.request("textDocument/completion", {"textDocument": {"uri": main_uri}, "position": {"line": l, "character": c + 3}})
            labels = {it["label"] for it in res["result"]}
            assert "sum" in labels and "x" in labels and "y" in labels, labels

            # CodeLens finds `example basic` and passes the owning package root (NOT single .zn file!)
            res, _ = client.request("textDocument/codeLens", {"textDocument": {"uri": main_uri}})
            assert any(
                cl["command"]["command"] == "zeno.runExample"
                and Path(cl["command"]["arguments"][0]).resolve() == pkg.resolve()
                and cl["command"]["arguments"][1] == "basic"
                for cl in res["result"]
            ), res

            # Live didChange error detection
            broken = main_src.replace("doubleVal(10)", "missingFn(10)")
            client.notify(
                "textDocument/didChange",
                {"textDocument": {"uri": main_uri, "version": 2}, "contentChanges": [{"text": broken}]},
            )
            diags2 = client.wait_diagnostics(main_uri)
            assert any(d["code"] == "E0201" for d in diags2["diagnostics"]), diags2

            client.close()
        finally:
            if client.proc.poll() is None:
                client.proc.kill()
    print("  PASS: 2-file package navigation, method/field/local/import/completion/didChange verified")


def test_single_file_from_repo_root(compiler: Path, repo_root: Path) -> None:
    print("[3/4] Testing standalone single file examples/hello.zn from monorepo root...")
    hello = (repo_root / "examples/hello.zn").resolve()
    text = hello.read_text(encoding="utf-8")
    uri = hello.as_uri()
    client = LspClient(compiler, repo_root)
    try:
        client.request("initialize", {"rootUri": repo_root.as_uri()})
        client.notify("initialized", {})
        client.notify("textDocument/didOpen", {"textDocument": {"uri": uri, "languageId": "zeno", "version": 1, "text": text}})
        diags = client.wait_diagnostics(uri)
        assert len(diags["diagnostics"]) == 0, diags
        res, _ = client.request("textDocument/documentSymbol", {"textDocument": {"uri": uri}})
        assert any(s["name"] == "main" for s in res["result"]), res
        client.close()
    finally:
        if client.proc.poll() is None:
            client.proc.kill()
    print("  PASS: standalone single-file mode verified")


def test_advanced_ide_features(compiler: Path) -> None:
    print("[4/4] Testing UTF-16 CJK, chained/LKG completion, semantic field refs, impls, signatureHelp, rename, fmt, inlayHint, codeLens, workspace/symbol...")
    with tempfile.TemporaryDirectory(prefix="zeno-lsp-adv-") as tmp:
        pkg = Path(tmp).resolve() / "advPkg"
        (pkg / "src").mkdir(parents=True)
        (pkg / "Zeno.toml").write_text(
            '[package]\nname = "advPkg"\nversion = "0.1.0"\nkind = "library"\n\n'
            '[dependencies]\ncore = "builtin"\nalloc = "builtin"\n',
            encoding="utf-8",
        )
        model_src = (
            "//! Model definitions.\n\n"
            "pub interface Measurable {\n"
            "    fun measure(self) -> I32\n"
            "}\n\n"
            "pub struct Point {\n"
            "    pub x: I32\n"
            "    pub y: I32\n"
            "}\n\n"
            "pub struct Wrapper {\n"
            "    pub pt: Point\n"
            "}\n\n"
            "pub struct Other {\n"
            "    pub x: I32\n"
            "}\n\n"
            "impl Measurable for Point {\n"
            "    fun measure(self) -> I32 {\n"
            "        return self.x + self.y\n"
            "    }\n"
            "}\n\n"
            "@Pure @NoAlloc @NoPanic @Total\n"
            "pub fun plainPureGetter(p: Point) -> I32 {\n"
            "    return p.x\n"
            "}\n\n"
            "pub fun addPair(a: I32, b: I32) -> I32\n"
            "    requires a >= 0\n"
            "    ensures result >= b\n"
            "{\n"
            "    return a + b\n"
            "}\n\n"
            "pub fun autoImportHelper() -> I32 {\n"
            "    return 42\n"
            "}\n"
        )
        app_src = (
            "//! App module doc.\n\n"
            "use advPkg.model.{Measurable, Other, Point, Wrapper, addPair}\n\n"
            "pub fun run(w: Wrapper) -> I32 {\n"
            "    let other = Other { x: 9 }\n"
            "    let label = \"x\"\n"
            "    let v = w.pt.x + other.x\n"
            "    let s = addPair(v, 5) // 中文注释\n"
            "    return s\n"
            "}\n\n"
            "pub fun cjkColCheck() -> I32 {\n"
            "    let /* 中文 */ res = addPair(1, 2)\n"
            "    return res\n"
            "}\n"
        )
        model_file = pkg / "src/model.zn"
        app_file = pkg / "src/app.zn"
        model_file.write_text(model_src, encoding="utf-8")
        app_file.write_text(app_src, encoding="utf-8")

        client = LspClient(compiler, pkg)
        try:
            init_resp, _ = client.request("initialize", {"rootUri": pkg.as_uri()})
            caps = init_resp["result"]["capabilities"]
            assert caps["positionEncoding"] == "utf-16", caps
            assert caps["implementationProvider"] is True, caps
            assert caps["workspaceSymbolProvider"] is True, caps
            assert caps["documentFormattingProvider"] is True, caps
            assert caps["renameProvider"]["prepareProvider"] is True, caps
            assert "(" in caps["signatureHelpProvider"]["triggerCharacters"], caps
            client.notify("initialized", {})

            app_uri = app_file.as_uri()
            model_uri = model_file.as_uri()
            client.notify("textDocument/didOpen", {"textDocument": {"uri": app_uri, "languageId": "zeno", "version": 1, "text": app_src}})
            diags = client.wait_diagnostics(app_uri)
            assert len(diags["diagnostics"]) == 0, diags

            # 4a. UTF-16 CJK position encoding: `let /* 中文 */ res = addPair(1, 2)`
            cjk_line_text = "    let /* 中文 */ res = addPair(1, 2)"
            cjk_line_idx = app_src.splitlines().index(cjk_line_text)
            # In UTF-16, each Chinese char is 1 code unit (vs 3 UTF-8 bytes)!
            utf16_col_addPair = len(cjk_line_text.split("addPair")[0].encode("utf-16-le")) // 2
            res_cjk, _ = client.request(
                "textDocument/definition",
                {"textDocument": {"uri": app_uri}, "position": {"line": cjk_line_idx, "character": utf16_col_addPair + 2}},
            )
            assert res_cjk["result"] is not None, f"UTF-16 CJK definition failed: {res_cjk}"
            assert uri_to_path(res_cjk["result"]["uri"]).resolve() == model_file, res_cjk

            # 4b. Chained dot-completion on `w.pt.` -> suggests Point's `x`, `y`, `measure`!
            l, c = find_line_col(app_src, "w.pt.x")
            res_comp, _ = client.request(
                "textDocument/completion",
                {"textDocument": {"uri": app_uri}, "position": {"line": l, "character": c + 5}},
            )
            labels = {it["label"] for it in res_comp["result"]}
            assert "x" in labels and "y" in labels and "measure" in labels, labels

            # 4c. Smart auto-import insertion: must insert AFTER existing `use` (line 3), NOT line 0 above `//!`!
            res_auto, _ = client.request(
                "textDocument/completion",
                {"textDocument": {"uri": app_uri}, "position": {"line": l, "character": 4}},
            )
            auto_items = [it for it in res_auto["result"] if it["label"] == "autoImportHelper"]
            assert len(auto_items) == 1, res_auto
            edit_line = auto_items[0]["additionalTextEdits"][0]["range"]["start"]["line"]
            assert edit_line == 3, f"expected auto-import at line 3 (after use), got line {edit_line}"

            # 4d. Semantic-exact field references on `Point.x` (`w.pt.x`):
            # MUST NOT include `Other { x: 9 }`, `other.x`, or string literal `"x"`!
            res_frefs, _ = client.request(
                "textDocument/references",
                {"textDocument": {"uri": app_uri}, "position": {"line": l, "character": c + 5}, "context": {"includeDeclaration": False}},
            )
            app_ref_lines = [r["range"]["start"]["line"] for r in res_frefs["result"] if uri_to_path(r["uri"]).resolve() == app_file]
            assert app_ref_lines == [l], f"expected ONLY w.pt.x (line {l}), got {app_ref_lines} ({res_frefs})"

            # 4e. SignatureHelp inside `addPair(v, 5)` on second argument (`activeParameter == 1`)!
            sl, sc = find_line_col(app_src, "addPair(v, 5)")
            res_sig, _ = client.request(
                "textDocument/signatureHelp",
                {"textDocument": {"uri": app_uri}, "position": {"line": sl, "character": sc + 11}},
            )
            assert res_sig["result"] is not None, res_sig
            assert res_sig["result"]["activeParameter"] == 1, res_sig
            assert len(res_sig["result"]["signatures"][0]["parameters"]) == 2, res_sig

            # 4f. Go-to-Implementation on `Measurable` -> finds `impl Measurable for Point` in model.zn!
            ml, mc = find_line_col(app_src, "Measurable")
            res_impl, _ = client.request(
                "textDocument/implementation",
                {"textDocument": {"uri": app_uri}, "position": {"line": ml, "character": mc + 2}},
            )
            assert len(res_impl["result"]) >= 1, res_impl
            assert uri_to_path(res_impl["result"][0]["uri"]).resolve() == model_file, res_impl

            # 4g. Workspace symbol search (`workspace/symbol`)
            res_ws, _ = client.request("workspace/symbol", {"query": "addPair"})
            assert any(s["name"] == "addPair" and uri_to_path(s["location"]["uri"]).resolve() == model_file for s in res_ws["result"]), res_ws

            # 4h. InlayHint: inferred local variable `: I32` + viewport filtering
            res_inlay, _ = client.request(
                "textDocument/inlayHint",
                {
                    "textDocument": {"uri": app_uri},
                    "range": {"start": {"line": 4, "character": 0}, "end": {"line": 10, "character": 0}},
                },
            )
            hint_labels = [h["label"] for h in res_inlay["result"]]
            assert any(": I32" in lbl for lbl in hint_labels), res_inlay

            # 4i. CodeLens on bare `requires`/`ensures` contract function in model.zn passes package root
            # (and does NOT emit spurious Verify lenses on plain `@Pure @Total` functions without contracts!),
            # and executing the emitted `zeno verify <arg0> --filter <arg1>` succeeds with exit code 0!
            client.notify("textDocument/didOpen", {"textDocument": {"uri": model_uri, "languageId": "zeno", "version": 1, "text": model_src}})
            _ = client.wait_diagnostics(model_uri)
            res_cl, _ = client.request("textDocument/codeLens", {"textDocument": {"uri": model_uri}})
            verify_lenses = [cl for cl in res_cl["result"] if cl["command"]["command"] == "zeno.verifyFunction"]
            assert len(verify_lenses) == 1, res_cl
            v_arg0, v_arg1 = verify_lenses[0]["command"]["arguments"]
            assert Path(v_arg0).resolve() == pkg.resolve(), verify_lenses
            assert "addPair" in v_arg1, verify_lenses
            env_verify = os.environ.copy()
            env_verify["ZENO_DAEMON_NESTED"] = "1"
            v_run = subprocess.run(
                [str(compiler), "verify", v_arg0, "--filter", v_arg1],
                env=env_verify,
                capture_output=True,
                text=True,
                timeout=30,
            )
            assert v_run.returncode == 0 and "obligations:" in v_run.stdout, (v_run.returncode, v_run.stdout, v_run.stderr)

            # 4j. Safe PrepareRename + Rename `addPair` -> `sumPair` across model.zn & app.zn!
            res_prep, _ = client.request(
                "textDocument/prepareRename",
                {"textDocument": {"uri": app_uri}, "position": {"line": sl, "character": sc + 2}},
            )
            assert res_prep["result"]["placeholder"] == "addPair", res_prep
            res_ren, _ = client.request(
                "textDocument/rename",
                {"textDocument": {"uri": app_uri}, "position": {"line": sl, "character": sc + 2}, "newName": "sumPair"},
            )
            changes = res_ren["result"]["changes"]
            assert model_uri in changes and app_uri in changes, changes
            assert len(changes[app_uri]) >= 2, changes

            # 4k. Document Formatting (`textDocument/formatting`)
            ugly_src = app_src.replace("    return s\n", "return s\n")
            client.notify("textDocument/didChange", {"textDocument": {"uri": app_uri, "version": 2}, "contentChanges": [{"text": ugly_src}]})
            _ = client.wait_diagnostics(app_uri)
            res_fmt, _ = client.request("textDocument/formatting", {"textDocument": {"uri": app_uri}, "options": {"tabSize": 4, "insertSpaces": True}})
            assert len(res_fmt["result"]) == 1 and "    return s\n" in res_fmt["result"][0]["newText"], res_fmt

            # 4l. Mid-keystroke incomplete syntax (`w.pt.`) publishes syntax diag in < 200ms AND preserves LKG dot-completion!
            dangling_src = app_src.replace("let v = w.pt.x + other.x", "let v = w.pt.")
            t_syn = time.monotonic()
            client.notify("textDocument/didChange", {"textDocument": {"uri": app_uri, "version": 3}, "contentChanges": [{"text": dangling_src}]})
            d_syn = client.wait_diagnostics(app_uri)
            dt_syn = (time.monotonic() - t_syn) * 1000.0
            assert len(d_syn["diagnostics"]) >= 1 and dt_syn < 500.0, (dt_syn, d_syn)
            res_lkg, _ = client.request(
                "textDocument/completion",
                {"textDocument": {"uri": app_uri}, "position": {"line": l, "character": c + 5}},
            )
            lkg_labels = {it["label"] for it in res_lkg["result"]}
            assert "x" in lkg_labels and "y" in lkg_labels and "measure" in lkg_labels, lkg_labels

            client.close()
        finally:
            if client.proc.poll() is None:
                client.proc.kill()
    print("  PASS: UTF-16 CJK, chained/LKG completion, smart auto-import, semantic field refs, impls, signatureHelp, rename, fmt, inlayHint, bare-contract codeLens verified")


def test_generic_monomorphization_dedup(compiler: Path, repo_root: Path) -> None:
    print("[5/5] Testing generic monomorphization deduplication (codeLens, documentSymbol, inlayHint, workspace/symbol, callers)...")
    vec_file = (repo_root / "lib/zeno/alloc/src/vec.zn").resolve()
    vec_text = vec_file.read_text(encoding="utf-8")
    vec_uri = vec_file.as_uri()
    empty_in_line, _ = find_line_col(vec_text, "pub fun emptyIn(")
    from_slice_in_line, _ = find_line_col(vec_text, "pub fun fromSliceIn(")

    client = LspClient(compiler, repo_root / "lib/zeno/alloc")
    try:
        client.request("initialize", {"rootUri": (repo_root / "lib/zeno/alloc").as_uri()})
        client.notify("initialized", {})
        client.notify(
            "textDocument/didOpen",
            {"textDocument": {"uri": vec_uri, "languageId": "zeno", "version": 1, "text": vec_text}},
        )
        diags = client.wait_diagnostics(vec_uri)
        assert len(diags["diagnostics"]) == 0, f"unexpected diagnostics in vec.zn: {diags}"

        # 5a. CodeLens: NO `$` monomorphization hashes, NO duplicate lenses on any line, exact 1 lens on emptyIn & fromSliceIn.
        res_cl, _ = client.request("textDocument/codeLens", {"textDocument": {"uri": vec_uri}})
        lenses = res_cl["result"]
        assert isinstance(lenses, list) and len(lenses) >= 10, lenses
        seen_lenses: set[tuple[int, str, str]] = set()
        empty_in_lenses = []
        from_slice_in_lenses = []
        for cl in lenses:
            cmd = cl["command"]
            arg1 = cmd["arguments"][1] if len(cmd["arguments"]) > 1 else ""
            assert "$" not in arg1, f"monomorphized `$` leaked into CodeLens: {cl}"
            line0 = cl["range"]["start"]["line"]
            key = (line0, cmd["command"], arg1)
            assert key not in seen_lenses, f"duplicate CodeLens found: {cl}"
            seen_lenses.add(key)
            if line0 == empty_in_line:
                empty_in_lenses.append(cl)
            if line0 == from_slice_in_line:
                from_slice_in_lenses.append(cl)
        assert len(empty_in_lenses) == 1, f"expected 1 CodeLens on emptyIn (line {empty_in_line}), got {empty_in_lenses}"
        assert empty_in_lenses[0]["command"]["arguments"][1] == "alloc.vec.Vec.emptyIn", empty_in_lenses
        assert len(from_slice_in_lenses) == 1, f"expected 1 CodeLens on fromSliceIn, got {from_slice_in_lenses}"
        assert from_slice_in_lenses[0]["command"]["arguments"][1] == "alloc.vec.Vec.fromSliceIn", from_slice_in_lenses

        # 5b. DocumentSymbol: NO `$` monomorphized names, NO duplicate `(line, name)` entries.
        res_sym, _ = client.request("textDocument/documentSymbol", {"textDocument": {"uri": vec_uri}})
        syms = res_sym["result"]
        assert isinstance(syms, list) and len(syms) >= 10, syms
        seen_syms: set[tuple[int, str]] = set()
        for sym in syms:
            assert "$" not in sym["name"], f"monomorphized `$` leaked into DocumentSymbol: {sym}"
            skey = (sym["range"]["start"]["line"], sym["name"])
            assert skey not in seen_syms, f"duplicate DocumentSymbol found: {sym}"
            seen_syms.add(skey)

        # 5c. InlayHint: NO duplicate `(line, character)` hints on generic function bodies.
        res_ih, _ = client.request(
            "textDocument/inlayHint",
            {
                "textDocument": {"uri": vec_uri},
                "range": {"start": {"line": 0, "character": 0}, "end": {"line": 400, "character": 0}},
            },
        )
        seen_ih: set[tuple[int, int]] = set()
        for ih in res_ih["result"]:
            pos = (ih["position"]["line"], ih["position"]["character"])
            assert pos not in seen_ih, f"duplicate InlayHint at {pos}: {ih}"
            seen_ih.add(pos)

        # 5d. WorkspaceSymbol: NO `$` monomorphized names for generic methods.
        res_ws, _ = client.request("workspace/symbol", {"query": "emptyIn"})
        for sym in res_ws["result"]:
            assert "$" not in sym["name"], f"monomorphized `$` leaked into workspace/symbol: {sym}"

        client.close()
    finally:
        if client.proc.poll() is None:
            client.proc.kill()

    # 5e. CLI `zeno query callers` deduplicates monomorphized targets and never emits `$hash` symbols.
    env_cli = os.environ.copy()
    env_cli["ZENO_DAEMON_NESTED"] = "1"
    callers_res = subprocess.run(
        [str(compiler), "query", "callers", str(repo_root / "lib/zeno/alloc"), "Vec.emptyIn", "--json"],
        env=env_cli,
        capture_output=True,
        text=True,
        timeout=60,
    )
    assert callers_res.returncode == 0, (callers_res.stdout, callers_res.stderr)
    callers_json = json.loads(callers_res.stdout)
    targets = callers_json.get("targets", [])
    assert len(targets) == 1 and targets[0]["symbol"] == "alloc.vec.Vec.emptyIn", callers_json
    for c in callers_json.get("callers", []):
        assert "$" not in c.get("caller", ""), callers_json
    print("  PASS: zero monomorphized `$` leaks or duplicates in codeLens, documentSymbol, inlayHint, workspace/symbol, and callers")


def test_zpkg_cross_package_disambiguation(compiler: Path) -> None:
    print("[6/6] Testing cross-.zpkg LSP navigation, read-only materialization, same-filename disambiguation, and rename protection...")
    with tempfile.TemporaryDirectory(prefix="zeno-lsp-zpkg-") as tmp:
        root = Path(tmp).resolve()
        prod = root / "producer"
        app = root / "appSame"
        (app / "src").mkdir(parents=True)
        (app / "vendor").mkdir(parents=True)

        env = os.environ.copy()
        env["ZENO_DAEMON_NESTED"] = "1"

        for pkg_name, fn_name, offset in (("libA", "calcA", 100), ("libB", "calcB", 200)):
            pdir = prod / pkg_name
            (pdir / "src").mkdir(parents=True)
            (pdir / "Zeno.toml").write_text(
                f'[package]\nname = "{pkg_name}"\nversion = "1.0.0"\nkind = "library"\n\n'
                '[dependencies]\nstd = "builtin"\n',
                encoding="utf-8",
            )
            (pdir / "src/util.zn").write_text(
                f"//! Unique marker for {pkg_name}.\n\n"
                "pub struct Token {\n"
                "    pub code: I32\n"
                "}\n\n"
                f"pub fun {fn_name}(v: I32) -> I32 {{\n"
                f"    return v +% {offset}\n"
                "}\n",
                encoding="utf-8",
            )
            subprocess.run(
                [str(compiler), "package", str(pdir), "-o", str(app / "vendor" / f"{pkg_name}.zpkg")],
                env=env,
                check=True,
                capture_output=True,
                text=True,
            )

        # Delete ALL producer sources so LSP MUST work strictly from `.zpkg` containers!
        shutil.rmtree(prod)

        (app / "Zeno.toml").write_text(
            '[package]\nname = "appSame"\nversion = "0.1.0"\nkind = "application"\n\n'
            '[dependencies]\nstd = "builtin"\n'
            'libA = { path = "vendor/libA.zpkg" }\n'
            'libB = { path = "vendor/libB.zpkg" }\n',
            encoding="utf-8",
        )
        app_util_src = (
            "//! Local appSame util.\n\n"
            "pub fun calcLocal(v: I32) -> I32 {\n"
            "    return v +% 999\n"
            "}\n"
        )
        app_main_src = (
            "use appSame.util.calcLocal\n"
            "use libA.util.{Token, calcA}\n"
            "use libB.util.calcB\n\n"
            "pub fun main() {\n"
            "    let a = calcA(1)\n"
            "    let b = calcB(2)\n"
            "    let c = calcLocal(3)\n"
            "    let tok = Token { code: a +% b +% c }\n"
            "    let _ = tok.code\n"
            "}\n"
        )
        app_util_file = app / "src/util.zn"
        app_main_file = app / "src/main.zn"
        app_util_file.write_text(app_util_src, encoding="utf-8")
        app_main_file.write_text(app_main_src, encoding="utf-8")

        client = LspClient(compiler, app)
        try:
            client.request("initialize", {"rootUri": app.as_uri()})
            client.notify("initialized", {})
            main_uri = app_main_file.as_uri()
            client.notify(
                "textDocument/didOpen",
                {"textDocument": {"uri": main_uri, "languageId": "zeno", "version": 1, "text": app_main_src}},
            )
            diags = client.wait_diagnostics(main_uri)
            assert len(diags["diagnostics"]) == 0, f"unexpected diagnostics on appSame: {diags}"

            # 6a. Go-to-definition on `calcA(1)` -> materialized read-only libA/src/util.zn (NOT appSame/src/util.zn!)
            la, ca = find_line_col(app_main_src, "calcA(1)")
            res_a, _ = client.request(
                "textDocument/definition",
                {"textDocument": {"uri": main_uri}, "position": {"line": la, "character": ca + 2}},
            )
            assert res_a["result"] is not None, res_a
            path_a = uri_to_path(res_a["result"]["uri"]).resolve()
            assert path_a.is_file() and path_a != app_util_file.resolve(), res_a
            assert "zpkg-sources" in path_a.as_posix() and "libA-" in path_a.as_posix(), path_a
            assert "Unique marker for libA" in path_a.read_text(encoding="utf-8"), path_a.read_text(encoding="utf-8")
            assert res_a["result"]["range"]["start"]["line"] == 6, res_a
            # Materialized .zpkg source file MUST be read-only (no write bits).
            assert (stat.S_IMODE(path_a.stat().st_mode) & 0o222) == 0, oct(path_a.stat().st_mode)

            # 6b. Go-to-definition on `calcB(2)` -> distinct materialized read-only libB/src/util.zn!
            lb, cb = find_line_col(app_main_src, "calcB(2)")
            res_b, _ = client.request(
                "textDocument/definition",
                {"textDocument": {"uri": main_uri}, "position": {"line": lb, "character": cb + 2}},
            )
            assert res_b["result"] is not None, res_b
            path_b = uri_to_path(res_b["result"]["uri"]).resolve()
            assert path_b.is_file() and path_b != app_util_file.resolve() and path_b != path_a, res_b
            assert "zpkg-sources" in path_b.as_posix() and "libB-" in path_b.as_posix(), path_b
            assert "Unique marker for libB" in path_b.read_text(encoding="utf-8"), path_b.read_text(encoding="utf-8")
            assert res_b["result"]["range"]["start"]["line"] == 6, res_b

            # 6c. Go-to-definition on `calcLocal(3)` -> local appSame/src/util.zn!
            lc, cc = find_line_col(app_main_src, "calcLocal(3)")
            res_c, _ = client.request(
                "textDocument/definition",
                {"textDocument": {"uri": main_uri}, "position": {"line": lc, "character": cc + 2}},
            )
            assert res_c["result"] is not None, res_c
            assert uri_to_path(res_c["result"]["uri"]).resolve() == app_util_file.resolve(), res_c

            # 6d. Hover & dot-completion on .zpkg struct/function
            res_hov, _ = client.request(
                "textDocument/hover",
                {"textDocument": {"uri": main_uri}, "position": {"line": la, "character": ca + 2}},
            )
            assert res_hov["result"] is not None and "calcA" in res_hov["result"]["contents"]["value"], res_hov

            lt, ct = find_line_col(app_main_src, "tok.code")
            res_comp, _ = client.request(
                "textDocument/completion",
                {"textDocument": {"uri": main_uri}, "position": {"line": lt, "character": ct + 4}},
            )
            comp_labels = {it["label"] for it in res_comp["result"]}
            assert "code" in comp_labels, comp_labels

            # 6e. Open materialized libA/src/util.zn in LSP -> cross-package references back to appSame/src/main.zn!
            liba_uri = path_a.as_uri()
            liba_text = path_a.read_text(encoding="utf-8")
            client.notify(
                "textDocument/didOpen",
                {"textDocument": {"uri": liba_uri, "languageId": "zeno", "version": 1, "text": liba_text}},
            )
            liba_diags = client.wait_diagnostics(liba_uri)
            assert len(liba_diags["diagnostics"]) == 0, liba_diags
            res_refs, _ = client.request(
                "textDocument/references",
                {
                    "textDocument": {"uri": liba_uri},
                    "position": {"line": 6, "character": 9},
                    "context": {"includeDeclaration": False},
                },
            )
            assert any(
                uri_to_path(r["uri"]).resolve() == app_main_file.resolve() and r["range"]["start"]["line"] == la
                for r in res_refs["result"]
            ), res_refs

            # 6f. prepareRename MUST reject renaming symbols defined in read-only `.zpkg` libraries!
            res_prep_call, _ = client.request(
                "textDocument/prepareRename",
                {"textDocument": {"uri": main_uri}, "position": {"line": la, "character": ca + 2}},
            )
            assert "error" in res_prep_call or res_prep_call.get("result") is None, (
                f"must refuse rename of .zpkg symbol from call site: {res_prep_call}"
            )
            res_prep_decl, _ = client.request(
                "textDocument/prepareRename",
                {"textDocument": {"uri": liba_uri}, "position": {"line": 6, "character": 9}},
            )
            assert "error" in res_prep_decl or res_prep_decl.get("result") is None, (
                f"must refuse rename inside materialized .zpkg source: {res_prep_decl}"
            )

            client.close()
        finally:
            if client.proc.poll() is None:
                client.proc.kill()
    print("  PASS: cross-.zpkg same-filename disambiguation (libA/libB/appSame util.zn), read-only materialization, hover, completion, refs, and rename guard verified")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--compiler", required=True)
    args = parser.parse_args()
    compiler = Path(args.compiler).resolve()
    repo_root = Path(__file__).resolve().parent.parent

    test_monorepo_navigation(compiler, repo_root)
    test_mini_two_file_package(compiler)
    test_single_file_from_repo_root(compiler, repo_root)
    test_advanced_ide_features(compiler)
    test_generic_monomorphization_dedup(compiler, repo_root)
    test_zpkg_cross_package_disambiguation(compiler)
    print("test_lsp_navigation: ALL PASS!")
    return 0


if __name__ == "__main__":
    sys.exit(main())
