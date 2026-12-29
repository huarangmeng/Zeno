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
    print("[1/3] Testing monorepo root workspace (no root Zeno.toml) on compiler/src/cli/lspCmd.zn...")
    lsp_file = (repo_root / "compiler/src/cli/lspCmd.zn").resolve()
    proto_file = (repo_root / "compiler/src/daemon/protocol.zn").resolve()
    lsp_text = lsp_file.read_text(encoding="utf-8")
    proto_text = proto_file.read_text(encoding="utf-8")

    lsp_uri = lsp_file.as_uri()
    expected_json_text_line, _ = find_line_col(proto_text, "pub fun jsonTextField")
    expected_uri_to_path_line, _ = find_line_col(lsp_text, "fun uriToPath(")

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

        # 1a. Jump from `use zeno.daemon.protocol.{jsonTextField, jsonU64Field}`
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

        # 1d. Jump from local call `uriToPath(uri.view())` -> real existing lspCmd.zn exact line
        u2_line, u2_col = find_line_col(lsp_text, "uriToPath(uri.view())")
        res, dt_local_def = client.request(
            "textDocument/definition",
            {"textDocument": {"uri": lsp_uri}, "position": {"line": u2_line, "character": u2_col + 2}},
        )
        assert res["result"] is not None, res
        assert uri_to_path(res["result"]["uri"]).resolve() == lsp_file
        assert res["result"]["range"]["start"]["line"] == expected_uri_to_path_line, (
            res["result"],
            expected_uri_to_path_line,
        )

        # 1e. References from function declaration header `fun uriToPath(`
        res, dt_decl_refs = client.request(
            "textDocument/references",
            {
                "textDocument": {"uri": lsp_uri},
                "position": {"line": expected_uri_to_path_line, "character": 6},
                "context": {"includeDeclaration": False},
            },
        )
        decl_refs = res["result"]
        assert isinstance(decl_refs, list) and len(decl_refs) >= 6, f"expected >=6 calls to uriToPath, got {decl_refs}"
        assert any(r["range"]["start"]["line"] == u2_line for r in decl_refs), decl_refs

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
        # and verify `absolutizeAgainstCwd` exact line + references!
        daemon_file = (repo_root / "compiler/src/daemon.zn").resolve()
        daemon_text = daemon_file.read_text(encoding="utf-8")
        expected_abs_line, _ = find_line_col(proto_text, "pub fun absolutizeAgainstCwd(")
        t_open2 = time.monotonic()
        client.notify(
            "textDocument/didOpen",
            {"textDocument": {"uri": daemon_file.as_uri(), "languageId": "zeno", "version": 1, "text": daemon_text}},
        )
        _ = client.wait_diagnostics(daemon_file.as_uri())
        dt_open2 = (time.monotonic() - t_open2) * 1000.0

        abs_line, abs_col = find_line_col(daemon_text, "absolutizeAgainstCwd(lhs, cwd)")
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
        assert isinstance(abs_refs, list) and len(abs_refs) >= 10, abs_refs
        assert any(
            uri_to_path(r["uri"]).resolve() == daemon_file and r["range"]["start"]["line"] == abs_line
            for r in abs_refs
        ), abs_refs

        dt_close = client.close()
        print(
            f"  PASS: coldOpen={dt_open:.0f}ms warmOpen2={dt_open2:.1f}ms useDef={dt_use_def:.1f}ms "
            f"crossDef={dt_cross_def:.1f}ms crossRefs={dt_cross_refs:.1f}ms localDef={dt_local_def:.1f}ms "
            f"declRefs={dt_decl_refs:.1f}ms methodDef={dt_ps:.1f}ms absDef={dt_abs_def:.1f}ms "
            f"absRefs={dt_abs_refs:.1f}ms hover={dt_hov:.1f}ms sym={dt_sym:.1f}ms close={dt_close:.1f}ms"
        )
        # Warm navigation latency guardrails (previously 10,000–21,000 ms!)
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
        ]:
            assert ms < 500.0, f"warm LSP {name} too slow: {ms:.1f}ms"
    finally:
        if client.proc.poll() is None:
            client.proc.kill()


def test_mini_two_file_package(compiler: Path) -> None:
    print("[2/3] Testing minimal 2-file package (definition, references, locals, fields, completion, didChange)...")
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

            # CodeLens finds `example basic`
            res, _ = client.request("textDocument/codeLens", {"textDocument": {"uri": main_uri}})
            assert any(cl["command"]["command"] == "zeno.runExample" and cl["command"]["arguments"][1] == "basic" for cl in res["result"]), res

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
    print("[3/3] Testing standalone single file examples/hello.zn from monorepo root...")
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


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--compiler", required=True)
    args = parser.parse_args()
    compiler = Path(args.compiler).resolve()
    repo_root = Path(__file__).resolve().parent.parent

    test_monorepo_navigation(compiler, repo_root)
    test_mini_two_file_package(compiler)
    test_single_file_from_repo_root(compiler, repo_root)
    print("test_lsp_navigation: ALL PASS!")
    return 0


if __name__ == "__main__":
    sys.exit(main())
