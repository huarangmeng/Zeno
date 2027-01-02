"""Integration test for ZPKC v1 (LZ4), thin CAS .zpkg, Ed25519 signing, remote cache, direct lld, and layout-3 SDKs."""
import argparse
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import platform
import shutil
import struct
import subprocess
import tarfile
import tempfile
import threading

from toolchain_sdk import HOSTS, build, create_clean_tarball


def write(root, name, kind, deps, source, version="1.0.0"):
    (root / "src").mkdir(parents=True)
    ver_line = f'version = "{version}"\n' if version is not None else ""
    (root / "Zeno.toml").write_text(
        f'[package]\nname = "{name}"\n{ver_line}kind = "{kind}"\n'
        f'[dependencies]\nstd = "builtin"\n{deps}\n'
    )
    (root / "src/lib.zn").write_text(source)


def expected_triple(env):
    explicit = env.get("ZENO_HOST_TRIPLE", "")
    if explicit:
        return explicit
    import platform
    return HOSTS[(platform.system(), platform.machine())]


def _lz4_decompress_block(src: bytes, expected_raw_len: int) -> bytes:
    out = bytearray()
    pos = 0
    n = len(src)
    while pos < n:
        token = src[pos]
        pos += 1
        lit_len = token >> 4
        if lit_len == 15:
            while True:
                b = src[pos]
                pos += 1
                lit_len += b
                if b != 255:
                    break
        out.extend(src[pos : pos + lit_len])
        pos += lit_len
        if pos >= n:
            break
        offset = src[pos] | (src[pos + 1] << 8)
        pos += 2
        assert offset > 0 and offset <= len(out), f"invalid LZ4 offset {offset} at out={len(out)}"
        match_len = (token & 0x0F) + 4
        if (token & 0x0F) == 15:
            while True:
                b = src[pos]
                pos += 1
                match_len += b
                if b != 255:
                    break
        for _ in range(match_len):
            out.append(out[-offset])
    assert len(out) == expected_raw_len, f"LZ4 size mismatch: {len(out)} != {expected_raw_len}"
    return bytes(out)


def read_zpkg_container(pkg_file: Path, return_meta: bool = False):
    assert pkg_file.is_file(), f"expected single-file ZPKC v1 container, got {pkg_file}"
    raw = pkg_file.read_bytes()
    assert len(raw) >= 64, pkg_file
    assert raw[0:4] == b"ZPKC", f"bad magic in {pkg_file}: {raw[0:4]!r}"
    ver, _flags, count, tbl_off, tbl_len = struct.unpack_from("<HHIQQ", raw, 4)
    assert ver == 1, f"expected ZPKC v1, got v{ver}"
    assert tbl_off + tbl_len == len(raw), pkg_file
    entries = {}
    codecs = {}
    compressed_entries = 0
    total_stored = 0
    total_raw = 0
    pos = tbl_off
    end = tbl_off + tbl_len
    for _ in range(count):
        (plen,) = struct.unpack_from("<I", raw, pos)
        pos += 4
        rel = raw[pos : pos + plen].decode("utf-8")
        pos += plen
        off, stored_len, raw_len, codec, _res = struct.unpack_from("<QQQHH", raw, pos)
        pos += 60  # off(8) + storedLen(8) + rawLen(8) + codec(2) + res(2) + hash256(32)
        blob = raw[off : off + stored_len]
        codecs[rel] = codec
        if codec == 1:
            compressed_entries += 1
            entries[rel] = _lz4_decompress_block(blob, raw_len)
        else:
            assert codec == 0 and stored_len == raw_len, (rel, codec, stored_len, raw_len)
            entries[rel] = blob
        total_stored += stored_len
        total_raw += raw_len
    assert pos == end, pkg_file
    if return_meta:
        return entries, dict(
            version=ver,
            compressed_entries=compressed_entries,
            total_stored=total_stored,
            total_raw=total_raw,
            codecs=codecs,
        )
    return entries


def _start_remote_cas_http_server(storage_dir: Path, required_token: str):
    stats = {"get_hits": 0, "get_misses": 0, "puts": 0}

    class CasHandler(BaseHTTPRequestHandler):
        def log_message(self, format, *args):
            return

        def _check_auth(self):
            if required_token and self.headers.get("Authorization") != f"Bearer {required_token}":
                self.send_response(401)
                self.end_headers()
                return False
            return True

        def _target_path(self):
            rel = self.path.lstrip("/")
            assert ".." not in rel
            return storage_dir / rel

        def do_GET(self):
            if not self._check_auth():
                return
            p = self._target_path()
            if p.is_file():
                data = p.read_bytes()
                stats["get_hits"] += 1
                self.send_response(200)
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)
            else:
                stats["get_misses"] += 1
                self.send_response(404)
                self.end_headers()

        def do_PUT(self):
            if not self._check_auth():
                return
            length = int(self.headers.get("Content-Length", "0"))
            body = self.rfile.read(length)
            p = self._target_path()
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(body)
            stats["puts"] += 1
            self.send_response(201)
            self.end_headers()

    server = ThreadingHTTPServer(("127.0.0.1", 0), CasHandler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    return server, stats


def _detect_host_lld() -> str:
    if platform.system() == "Darwin":
        for cand in ("/opt/homebrew/opt/lld/bin/ld64.lld", "/usr/local/opt/lld/bin/ld64.lld"):
            if Path(cand).is_file():
                return cand
        return shutil.which("ld64.lld") or ""
    if platform.system() == "Linux":
        return shutil.which("ld.lld") or ""
    return ""


def _find_llvm_tool(name: str) -> str:
    for cand in (
        f"/opt/homebrew/opt/llvm@23/bin/{name}",
        f"/opt/homebrew/opt/llvm/bin/{name}",
        f"/usr/local/opt/llvm/bin/{name}",
        shutil.which(name) or "",
    ):
        if cand and Path(cand).is_file():
            return cand
    return ""


def _assert_clean_zpkg_scope(
    entries: dict,
    prefix: str,
    compiler_sha: str,
    require_native: bool = True,
    require_bitcode: bool = True,
    require_sources: bool = True,
    verify_debug_metadata: bool = False,
):
    pfx = (prefix + "/") if prefix else ""
    scoped = {}
    for rel, data in entries.items():
        if pfx:
            if not rel.startswith(pfx):
                continue
            sub = rel[len(pfx) :]
        else:
            sub = rel
        if sub.startswith("deps/"):
            continue
        scoped[sub] = data
    assert "Zeno.toml" in scoped, (prefix, sorted(scoped))
    assert "artifact/index" in scoped, (prefix, sorted(scoped))
    idx_blob = scoped["artifact/index"]
    assert idx_blob[:4] == b"ZPKX" and struct.unpack_from("<H", idx_blob, 4)[0] == 1, (
        prefix,
        idx_blob[:16],
    )
    assert b"zeno-pkg-abi-1" in idx_blob, f"{prefix}: expected publishedPackageAbiVersion in ZPKX"
    zpas = [k for k in scoped if k.startswith("artifact/semantic/") and k.endswith(".zpa")]
    native_zobjs = [k for k in scoped if k.startswith("objects/native/") and k.endswith(".zobj")]
    bc_zobjs = [k for k in scoped if k.startswith("objects/bitcode/") and k.endswith(".zobj")]
    src_files = [k for k in scoped if k.startswith("sources/") and k.endswith(".zn")]
    assert len(zpas) == 1, (prefix, zpas)
    if require_native:
        assert len(native_zobjs) >= 1, (prefix, native_zobjs)
    if require_bitcode:
        assert len(bc_zobjs) >= 1, (prefix, bc_zobjs)
    if require_sources:
        assert len(src_files) >= 1, (prefix, src_files)
    # Decoupled published package ABI: ZPKA blob carries stable ABI tag, never producer exe digest.
    zpa_blob = scoped[zpas[0]]
    assert b"zeno-pkg-abi-1" in zpa_blob, f"{prefix}: expected publishedPackageAbiVersion in ZPKA"
    assert compiler_sha.encode("ascii") not in zpa_blob, f"{prefix}: producer digest leaked into ZPKA"
    # Clean unified layout: zero legacy/redundant directories or loose metadata files.
    for k in scoped:
        assert k not in ("source.id", "package.id"), f"legacy loose id file leaked: {k}"
        assert not k.startswith("artifact/sem/"), f"legacy artifact/sem path: {k}"
        assert not k.startswith("artifact/idx/"), f"legacy artifact/idx path: {k}"
        assert not k.startswith("artifact/var/"), f"legacy artifact/var path: {k}"
        assert not k.startswith("artifact/blk/"), f"unexpected sharded blk path: {k}"
        assert not k.startswith("artifact/tmp/"), f"unexpected tmp path: {k}"
        assert not k.startswith("ide/"), f"redundant ide/ directory must not exist: {k}"
        assert not k.startswith("debug/"), f"redundant debug/ directory must not exist: {k}"
        assert not k.endswith(".irh"), f"unexpected .irh path: {k}"
        assert not k.endswith(".zti"), f"unexpected .zti path: {k}"
        if k.endswith(".zn"):
            assert k.startswith("sources/"), f"unexpected .zn outside sources/: {k}"
        if k.startswith("objects/"):
            assert k.startswith("objects/native/") or k.startswith("objects/bitcode/"), (
                f"unclassified object path: {k}"
            )
    if verify_debug_metadata:
        llvm_dis = _find_llvm_tool("llvm-dis")
        llvm_dwarfdump = _find_llvm_tool("llvm-dwarfdump")
        with tempfile.TemporaryDirectory() as dtmp:
            dtp = Path(dtmp)
            if llvm_dis and bc_zobjs:
                for idx_i, bk in enumerate(sorted(bc_zobjs)):
                    raw_zobj = scoped[bk]
                    assert raw_zobj[:4] == b"ZOB2" and len(raw_zobj) > 44, (bk, raw_zobj[:8])
                    bc_file = dtp / f"bc_{idx_i}.bc"
                    bc_file.write_bytes(raw_zobj[44:])
                    dis = subprocess.check_output([llvm_dis, str(bc_file), "-o", "-"], text=True)
                    assert "!DICompileUnit(" not in dis and "!DILocation(" not in dis, (
                        f"{prefix}: Release bitcode {bk} must stay pure without !dbg metadata"
                    )
            if llvm_dwarfdump and native_zobjs:
                nat_with_dwarf = 0
                for idx_i, nk in enumerate(sorted(native_zobjs)):
                    raw_zobj = scoped[nk]
                    assert raw_zobj[:4] == b"ZOB2" and len(raw_zobj) > 44, (nk, raw_zobj[:8])
                    obj_file = dtp / f"nat_{idx_i}.o"
                    obj_file.write_bytes(raw_zobj[44:])
                    dump = subprocess.check_output(
                        [llvm_dwarfdump, "--debug-info", str(obj_file)], text=True
                    )
                    if "DW_TAG_subprogram" in dump:
                        nat_with_dwarf += 1
                assert nat_with_dwarf >= 1, f"{prefix}: Native objects missing FullDebug DWARF info"
    return scoped


def assert_clean_zpkg(
    pkg_file: Path,
    compiler_sha: str,
    expected_deps=(),
    verify_debug_metadata: bool = False,
):
    entries, meta = read_zpkg_container(pkg_file, return_meta=True)
    assert meta["version"] == 1, f"expected ZPKC v1 container, got v{meta['version']}"
    assert meta["compressed_entries"] >= 1 and meta["total_stored"] < meta["total_raw"], (
        f"expected LZ4 compression savings in {pkg_file}: {meta}"
    )
    root_scoped = _assert_clean_zpkg_scope(
        entries, "", compiler_sha, verify_debug_metadata=verify_debug_metadata
    )
    for dep in expected_deps:
        _assert_clean_zpkg_scope(
            entries,
            f"deps/{dep}.zpkg",
            compiler_sha,
            verify_debug_metadata=verify_debug_metadata,
        )
    return root_scoped


def verify(exe):
    env = dict(os.environ, ZENO_DAEMON_NESTED="1")
    triple = expected_triple(env)
    compiler_sha = hashlib.sha256(exe.read_bytes()).hexdigest()
    sdk_root = exe.resolve().parent.parent
    is_sdk = (sdk_root / "toolchain.toml").is_file()

    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
        root = Path(tmp)
        src = root / "producer"
        write(src / "leaf", "leaf", "library", "", "pub fun number() -> I32 { return 41 }\n")
        write(
            src / "kit",
            "kit",
            "library",
            'leaf = { path = "../leaf" }',
            "use leaf.lib.number\nfun helper() -> I32 { return number() +% 1 }\n"
            "pub fun pair<T>(x: T) -> (T, I32) { return (move x, helper()) }\n",
        )
        with (src / "kit/Zeno.toml").open("a") as manifest:
            manifest.write(
                '[tests.dependencies]\nfixture = { path = "../testOnly" }\n'
                '[benchmark.dependencies]\ninputs = { path = "../benchmarkOnly" }\n'
            )
        (src / "kit/src/project.zn").write_text(
            'use std.io\nfun first() -> I32 { io.println("first")\nreturn 1 }\n'
            'fun second() -> I32 { io.println("second")\nreturn 2 }\n'
            'fun third() -> I32 { io.println("third")\nreturn 3 }\n'
            "pub fun choose<T>(x: T, outer: Bool, inner: Bool) -> (T, I32) {\n"
            "return if outer { if inner { (move x, first()) } else { (move x, second()) } }"
            " else { (move x, third()) }\n}\n"
            "const base: (I32, I32) = (3, 8)\n"
            "pub fun counted<T>(x: T, n: I32) -> (T, I32) {\n"
            "var i: I32 = 0\nwhile i < n { i +%= 1 }\n"
            "let step = i\nlet apply = |v: I32| { step +% v }\n"
            "return (move x, apply(base.0))\n}\n"
        )

        # 1. Removed legacy flags and library profile flags MUST be rejected with usage error (exit code 2).
        for bad_args in (
            [exe, "package", "--project", src / "kit", "-o", root / "legacy1.zpkg"],
            [exe, "package", src / "kit", "--dest", root / "legacy2.zpkg"],
            [exe, "package", src / "kit", "--verify"],
            [exe, "package", src / "kit", "--debug"],
            [exe, "package", src / "kit", "--release"],
            [exe, "clean", "--cache"],
            [exe, "diff", src / "kit", "--against", src / "kit"],
            [exe, "stats"],
            [exe, "editor-session", src / "kit"],
            [exe, "build", src / "kit", "--dev"],
        ):
            bad_cli = subprocess.run(bad_args, env=env, capture_output=True)
            assert bad_cli.returncode == 2, (bad_args, bad_cli.returncode, bad_cli.stderr)

        # 2. --dry-run from library root plans ONE unified complete `.zpkg` without writing.
        kit_dir = src / "kit"
        dry = json.loads(
            subprocess.check_output([exe, "package", "--dry-run", "--json"], cwd=kit_dir, env=env)
        )
        assert dry["status"] == "dry_run" and dry["dry_run"] is True, dry
        assert dry["package"] == "kit" and dry["version"] == "1.0.0" and dry["target"] == triple, dry
        assert [o["profile"] for o in dry["outputs"]] == ["complete"], dry
        assert not (kit_dir / "build/out").exists(), "dry-run must not create build/out"

        # 3. Zero-arg `zeno package` emits ONE unified complete ZPKC v1 `.zpkg` under build/out/<triple>/.
        unified = json.loads(subprocess.check_output([exe, "package", "--json"], cwd=kit_dir, env=env))
        assert unified["status"] == "ok" and unified["target"] == triple, unified
        assert len(unified["outputs"]) == 1, unified
        unified_pkg = kit_dir / "build/out" / triple / "kit-1.0.0.zpkg"
        assert Path(unified["outputs"][0]["path"]).resolve() == unified_pkg.resolve(), unified
        assert unified["outputs"][0]["profile"] == "complete", unified
        assert unified["outputs"][0]["verified"] and unified["outputs"][0]["reused_packages"] >= 2, unified
        root_scoped = assert_clean_zpkg(
            unified_pkg,
            compiler_sha=compiler_sha,
            expected_deps=("leaf",),
            verify_debug_metadata=True,
        )
        manifest_txt = root_scoped["Zeno.toml"].decode("utf-8")
        assert "testOnly" not in manifest_txt and "benchmarkOnly" not in manifest_txt
        assert "sources/src/lib.zn" in root_scoped and "sources/src/project.zn" in root_scoped, sorted(root_scoped)

        # 4. Existing destination refused without --force; allowed with --force (and --no-verify works).
        refused = subprocess.run([exe, "package"], cwd=kit_dir, env=env, capture_output=True)
        assert refused.returncode == 1 and b"--force" in refused.stderr, refused.stderr
        forced = json.loads(
            subprocess.check_output(
                [exe, "package", "--force", "--no-verify", "--json"],
                cwd=kit_dir,
                env=env,
            )
        )
        assert len(forced["outputs"]) == 1 and forced["outputs"][0]["overwrote"] is True, forced
        assert forced["outputs"][0]["verified"] is False, forced

        # 5. Library WITHOUT `version` in Zeno.toml defaults cleanly to 0.0.0.
        nover = root / "noVerLib"
        write(nover, "noVerLib", "library", "", "pub fun seven() -> I32 { return 7 }\n", version=None)
        nv_out = json.loads(
            subprocess.check_output([exe, "package", "--json"], cwd=nover, env=env)
        )
        assert nv_out["version"] == "0.0.0", nv_out
        nv_pkg_path = nover / "build/out" / triple / "noVerLib-0.0.0.zpkg"
        assert Path(nv_out["outputs"][0]["path"]).resolve() == nv_pkg_path.resolve(), nv_out
        nv_scoped = assert_clean_zpkg(nv_pkg_path, compiler_sha=compiler_sha)
        assert 'version = "0.0.0"' in nv_scoped["Zeno.toml"].decode("utf-8")

        custom_out_dir = root / "dist"
        nv_dir_out = json.loads(
            subprocess.check_output(
                [exe, "package", nover, "--target", triple, "-o", custom_out_dir, "--json"],
                env=env,
            )
        )
        nv_dir_path = custom_out_dir / triple / "noVerLib-0.0.0.zpkg"
        assert Path(nv_dir_out["outputs"][0]["path"]).resolve() == nv_dir_path.resolve(), nv_dir_out
        assert_clean_zpkg(nv_dir_path, compiler_sha=compiler_sha)

        # 6. Explicit `-o <dest.zpkg>` builds a single unified complete ZPKC v1 file (native Debug + Release bitcode).
        published = root / "staged" / "kit.zpkg"
        combined = json.loads(
            subprocess.check_output([exe, "package", kit_dir, "-o", published, "--json"], env=env)
        )
        assert len(combined["outputs"]) == 1 and combined["outputs"][0]["profile"] == "complete", combined
        assert_clean_zpkg(
            published, compiler_sha=compiler_sha, expected_deps=("leaf",)
        )

        # Relocate unified single-file `.zpkg` packages and delete ALL producer sources!
        app = root / "user"
        write(
            app,
            "consumer",
            "application",
            'kit = { path = "vendor/kit.zpkg" }',
            "use kit.lib.pair\nuse kit.project.{choose, counted}\nuse std.io\nstruct Fruit { n: I32 }\n"
            "pub fun main() {\nlet p = pair::<Fruit>(Fruit { n: 7 })\n"
            "let a = choose::<Fruit>(Fruit { n: 8 }, true, true)\n"
            "let b = choose::<Fruit>(Fruit { n: 9 }, true, false)\n"
            "let c = choose::<Fruit>(Fruit { n: 10 }, false, true)\n"
            "let d = counted::<Fruit>(Fruit { n: 11 }, 4)\n"
            "if d.0.n == 11 && d.1 == 7 && p.0.n == 7 && p.1 == 42 && a.0.n == 8 && a.1 == 1 && "
            'b.0.n == 9 && b.1 == 2 && c.0.n == 10 && c.1 == 3 { io.println("ok") } }\n',
        )
        (app / "src/lib.zn").rename(app / "src/main.zn")
        vendor = app / "vendor"
        vendor.mkdir()
        reloc_default = vendor / "kit-default.zpkg"
        package = vendor / "kit.zpkg"
        unified_pkg.rename(reloc_default)
        manifest = app / "Zeno.toml"
        installed_manifest = manifest.read_text()
        manifest.write_text(installed_manifest.replace("vendor/kit.zpkg", "../producer/kit"))
        expected = b"first\nsecond\nthird\nok\n"
        _, _, reference = build(exe, app, root / "source-reference", False, True)
        assert subprocess.check_output([reference], cwd=root).replace(b"\r\n", b"\n") == expected
        shutil.rmtree(src)
        published.rename(package)

        # 7. Consume unified `.zpkg` across both Debug and Release (and `-g` for both) with ZERO upstream recompiles!
        manifest.write_text(installed_manifest.replace("vendor/kit.zpkg", "vendor/kit-default.zpkg"))
        for release, dbg_flag, label in (
            (False, False, "uni-debug"),
            (False, True, "uni-debug-g"),
            (True, False, "uni-release"),
            (True, True, "uni-release-g"),
        ):
            _, stats, binary = build(
                exe, app, root / label, release, False, debug_info=dbg_flag
            )
            assert stats["packages_reused"] >= 2, (label, stats)
            if is_sdk:
                assert (
                    stats["packages_reused"],
                    stats["packages_compiled"],
                    stats["package_objects_compiled"],
                    stats.get("package_files_parsed", 0),
                ) == (6, 0, 0, 0), (label, stats)
            assert subprocess.check_output([binary], cwd=root).replace(b"\r\n", b"\n") == expected

        # 8. Consume combined vendor/kit.zpkg across search, check, test, debug, debug -g, --jobs 1, release, and tamper rejection.
        manifest.write_text(installed_manifest)
        search_cache = root / "discovery-cache"
        query = json.loads(
            subprocess.check_output(
                [exe, "query", "search", app, "kit.lib", "--deps", "--cache-dir", search_cache],
                cwd=root,
                env=env,
            )
        )
        assert query["coverage"]["status"] == "complete", query["coverage"]
        assert any(
            row["importPath"] == "kit.lib.pair" and "pair<" in row["signature"]
            for row in query["items"]
        ), query["items"]
        assert not any(row["symbol"] == "kit.lib.helper" for row in query["items"])
        assert not any(p.is_file() for p in search_cache.rglob("*"))
        subprocess.run([exe, "check", app, "--cache-dir", root / "check"], cwd=root, env=env, check=True)
        for release in (False, True):
            _, stats, binary = build(
                exe, app, root / ("release" if release else "debug"), release, False
            )
            assert stats["packages_reused"] >= 2, stats
            if is_sdk:
                assert (
                    stats["packages_reused"],
                    stats["packages_compiled"],
                    stats["package_objects_compiled"],
                ) == (6, 0, 0), stats
            assert subprocess.check_output([binary], cwd=root).replace(b"\r\n", b"\n") == expected

        # 8b. `zeno test` on a project consuming a source-free `.zpkg` MUST reuse `.zpkg` cleanly!
        zpkg_test_app = root / "zpkg-test-consumer"
        write(
            zpkg_test_app,
            "zpkgTestConsumer",
            "application",
            'kit = { path = "../user/vendor/kit.zpkg" }',
            "use kit.lib.pair\nuse kit.project.counted\n"
            "pub fun main() {}\n"
            "example consumesPrecompiledZpkgInTest {\n"
            "    let p = pair::<I32>(7)\n"
            "    let c = counted::<I32>(11, 4)\n"
            "    expect p.0 == 7 && p.1 == 42 && c.0 == 11 && c.1 == 7\n"
            "}\n",
        )
        (zpkg_test_app / "src/lib.zn").rename(zpkg_test_app / "src/main.zn")
        test_zpkg_stats = root / "zpkg-test-stats.json"
        subprocess.run(
            [exe, "test", zpkg_test_app, "--cache-dir", root / "zpkg-test-cache"],
            cwd=root,
            env=dict(env, ZENO_STATS_JSON=str(test_zpkg_stats)),
            check=True,
        )
        tzs = json.loads(test_zpkg_stats.read_text())
        assert tzs["packages_reused"] >= 2, tzs

        # 8c. `-g` debug-info fallback AND `--jobs 1` MUST both work cleanly against `.zpkg`!
        _, dbg_g_stats, dbg_g_bin = build(exe, app, root / "zpkg-dbg-g", False, False, debug_info=True)
        assert dbg_g_stats["packages_reused"] >= 2, dbg_g_stats
        assert subprocess.check_output([dbg_g_bin], cwd=root).replace(b"\r\n", b"\n") == expected
        j1_bin = root / ("zpkg-j1.exe" if "windows" in triple.lower() else "zpkg-j1")
        j1_stats = root / "zpkg-j1-stats.json"
        subprocess.run(
            [exe, "build", app, "--release", "--jobs", "1", "--cache-dir", root / "zpkg-j1-cache", "-o", j1_bin],
            cwd=root,
            env=dict(env, ZENO_STATS_JSON=str(j1_stats)),
            check=True,
        )
        j1s = json.loads(j1_stats.read_text())
        assert j1s["packages_reused"] >= 2, j1s
        assert subprocess.check_output([j1_bin], cwd=root).replace(b"\r\n", b"\n") == expected

        # 8d. Depending on a `kind = "application"` package MUST be rejected cleanly!
        bad_app_dep = root / "dep-app-target"
        write(bad_app_dep, "depAppTarget", "application", "", "pub fun main() {}\n")
        (bad_app_dep / "src/lib.zn").rename(bad_app_dep / "src/main.zn")
        bad_consumer = root / "dep-app-consumer"
        write(
            bad_consumer,
            "depAppConsumer",
            "application",
            'depAppTarget = { path = "../dep-app-target" }',
            "pub fun main() {}\n",
        )
        (bad_consumer / "src/lib.zn").rename(bad_consumer / "src/main.zn")
        bad_dep_res = subprocess.run(
            [exe, "check", bad_consumer, "--cache-dir", root / "bad-app-dep-cache"],
            cwd=root,
            env=env,
            capture_output=True,
            text=True,
        )
        assert bad_dep_res.returncode != 0 and 'kind = "application"' in (bad_dep_res.stderr + bad_dep_res.stdout), (
            bad_dep_res.returncode,
            bad_dep_res.stdout,
            bad_dep_res.stderr,
        )

        # 8e. Release multi-CGU `.zpkg` (workload >= 285 KiB) splits into 4 Release bitcode CGUs!
        big_lib = root / "bigMultiCguLib"
        body_pad = "".join(f"    acc = acc +% (x ^ {k})\n" for k in range(36))
        big_fns = [
            f"pub fun fn_{idx}(x: I32) -> I32 {{\n    var acc: I32 = x +% {idx}\n{body_pad}    return acc\n}}\n"
            for idx in range(320)
        ]
        write(big_lib, "bigMultiCguLib", "library", "", "".join(big_fns))
        big_zpkg = root / "bigMultiCguLib.zpkg"
        subprocess.run(
            [exe, "package", big_lib, "-o", big_zpkg],
            cwd=root,
            env=env,
            check=True,
        )
        big_entries = read_zpkg_container(big_zpkg)
        big_bc_zobjs = [k for k in big_entries if k.startswith("objects/bitcode/") and k.endswith(".zobj")]
        big_nat_zobjs = [k for k in big_entries if k.startswith("objects/native/") and k.endswith(".zobj")]
        assert len(big_bc_zobjs) == 4, f"expected 4 Release CGU bitcode .zobj files for multi-CGU library, got {len(big_bc_zobjs)}"
        assert len(big_nat_zobjs) >= 1, f"expected Debug native .zobj files in unified .zpkg, got {big_nat_zobjs}"

        # 9. Tampering with a single byte inside single-file ZPKC v1 `.zpkg` MUST be rejected!
        tampered_bytes = bytearray(package.read_bytes())
        tampered_bytes[80] ^= 0xFF
        package.write_bytes(bytes(tampered_bytes))
        bad = subprocess.run(
            [exe, "build", app, "--cache-dir", root / "bad-cache", "-o", root / "bad"],
            cwd=root,
            env=env,
            capture_output=True,
        )
        assert bad.returncode and not (root / "bad").exists(), bad.stderr
        assert not list(vendor.rglob("build"))

        # 9b. Thin `.zpkg` (`--thin`) + global CAS deduplication across diamond dependencies!
        thin_src = root / "thin-producer"
        thin_cas = root / "zpkg-cas"
        thin_env = dict(env, ZENO_ZPKG_CAS_DIR=str(thin_cas))
        write(thin_src / "commonLeaf", "commonLeaf", "library", "", "pub fun base() -> I32 { return 20 }\n")
        write(
            thin_src / "leftKit",
            "leftKit",
            "library",
            'commonLeaf = { path = "../commonLeaf" }',
            "use commonLeaf.lib.base\npub fun leftVal() -> I32 { return base() +% 1 }\n",
        )
        write(
            thin_src / "rightKit",
            "rightKit",
            "library",
            'commonLeaf = { path = "../commonLeaf" }',
            "use commonLeaf.lib.base\npub fun rightVal() -> I32 { return base() +% 2 }\n",
        )
        thin_vendor = root / "thin-vendor"
        thin_vendor.mkdir()
        left_zpkg = thin_vendor / "leftKit.zpkg"
        right_zpkg = thin_vendor / "rightKit.zpkg"
        subprocess.run(
            [exe, "package", thin_src / "leftKit", "--thin", "-o", left_zpkg],
            env=thin_env,
            check=True,
        )
        subprocess.run(
            [exe, "package", thin_src / "rightKit", "--thin", "-o", right_zpkg],
            env=thin_env,
            check=True,
        )
        left_entries = read_zpkg_container(left_zpkg)
        right_entries = read_zpkg_container(right_zpkg)
        assert not any(k.startswith("deps/") for k in left_entries), sorted(left_entries)
        assert not any(k.startswith("deps/") for k in right_entries), sorted(right_entries)
        assert "cas:" in left_entries["Zeno.toml"].decode("utf-8"), left_entries["Zeno.toml"]
        assert "cas:" in right_entries["Zeno.toml"].decode("utf-8"), right_entries["Zeno.toml"]
        cas_files = sorted(thin_cas.glob("*.zpkg"))
        assert len(cas_files) == 1, f"diamond dep commonLeaf must deduplicate to 1 CAS file, got {cas_files}"
        shutil.rmtree(thin_src)
        thin_app = root / "thin-app"
        write(
            thin_app,
            "thinConsumer",
            "application",
            'leftKit = { path = "../thin-vendor/leftKit.zpkg" }\n'
            'rightKit = { path = "../thin-vendor/rightKit.zpkg" }',
            "use leftKit.lib.leftVal\nuse rightKit.lib.rightVal\nuse std.io\n"
            'pub fun main() { if leftVal() +% rightVal() == 43 { io.println("thin-cas-ok") } }\n',
        )
        (thin_app / "src/lib.zn").rename(thin_app / "src/main.zn")
        _, thin_stats, thin_bin = build(exe, thin_app, root / "thin-build", False, False, base_env=thin_env)
        assert thin_stats["packages_reused"] >= 3, thin_stats
        assert subprocess.check_output([thin_bin], cwd=root).replace(b"\r\n", b"\n") == b"thin-cas-ok\n"

        # 9c. Remote Build Cache (`ZENO_REMOTE_CACHE`) over live HTTP CAS server with Bearer auth!
        remote_store = root / "remote-cas-store"
        remote_token = "zeno-test-secret-token"
        cas_server, cas_stats = _start_remote_cas_http_server(remote_store, remote_token)
        try:
            cas_url = f"http://127.0.0.1:{cas_server.server_port}"
            rc_app = root / "rc-app.zn"
            rc_app.write_text('use std.io\npub fun main() { io.println("remote-cache-ok") }\n')
            rc_env_rw = dict(
                env,
                ZENO_REMOTE_CACHE=cas_url,
                ZENO_REMOTE_CACHE_TOKEN=remote_token,
            )
            _, rc_st1, rc_bin1 = build(exe, rc_app, root / "rc-cold-1", False, False, base_env=rc_env_rw)
            assert subprocess.check_output([rc_bin1], cwd=root).replace(b"\r\n", b"\n") == b"remote-cache-ok\n"
            assert cas_stats["puts"] >= 1, f"expected remote cache uploads, got {cas_stats}, rc_st1={rc_st1}"

            # Brand-new empty local cache dir in READONLY mode MUST hydrate from HTTP remote cache!
            rc_env_ro = dict(rc_env_rw, ZENO_REMOTE_CACHE_READONLY="1")
            _, rc_st2, rc_bin2 = build(exe, rc_app, root / "rc-cold-2", False, False, base_env=rc_env_ro)
            assert subprocess.check_output([rc_bin2], cwd=root).replace(b"\r\n", b"\n") == b"remote-cache-ok\n"
            assert cas_stats["get_hits"] >= 1, f"expected remote cache GET hits, got {cas_stats}"
            assert rc_st2["objects_compiled"] == 0, f"expected 0 compiled objects on remote cache hit: {rc_st2}"
        finally:
            cas_server.shutdown()
            cas_server.server_close()

        # 9d. Pure-Zeno RFC 8032 Ed25519 keygen CLI test!
        key_file = root / "release.key"
        kg = json.loads(
            subprocess.check_output([exe, "toolchain", "keygen", "-o", key_file, "--json"], env=env)
        )
        assert kg["status"] == "ok" and len(kg["public_key"]) == 64, kg
        assert key_file.is_file() and Path(str(key_file) + ".pub").is_file()

        # 9e. Direct `lld` zero-clang link driver (`ZENO_LINK_DRIVER=lld`) on Darwin/Linux when lld exists!
        if _detect_host_lld():
            direct_app = root / "direct-lld-app.zn"
            direct_app.write_text('use std.io\npub fun main() { io.println("direct-lld-ok") }\n')
            direct_env = dict(env, ZENO_LINK_DRIVER="lld")
            _, _, direct_bin = build(exe, direct_app, root / "direct-lld-run", False, False, base_env=direct_env)
            assert subprocess.check_output([direct_bin], cwd=root).replace(b"\r\n", b"\n") == b"direct-lld-ok\n"

        # 9f. Multi-module application packaging (`zeno package` for kind="application") & `res/` system!
        verify_app_packaging_and_resources(exe, root, triple, env)

        # 10. When running against an installed layout-3 SDK, test toolchain CLI + install/shim + debug -g + freestanding!
        if is_sdk:
            tc_info = json.loads(
                subprocess.check_output([exe, "toolchain", "info", "--json"], env=env)
            )
            assert tc_info["status"] == "ok" and tc_info["layout"] == 3, tc_info
            assert tc_info["pkg_abi"] == "zeno-pkg-abi-1", tc_info
            tc_ver = json.loads(
                subprocess.check_output([exe, "toolchain", "verify", "--json"], env=env)
            )
            assert tc_ver["ok"] is True and tc_ver["zpkgs_verified"] >= 4, tc_ver
            tc_tgts = json.loads(
                subprocess.check_output([exe, "toolchain", "target", "list", "--json"], env=env)
            )
            assert any(t["triple"] == triple for t in tc_tgts["targets"]), tc_tgts

            # Test `toolchain install <tar.gz>` + `toolchain shim` + `zeno-toolchain.toml` project pinning!
            if platform.system() != "Windows":
                sdk_tar = root / "test-sdk.tar.gz"
                create_clean_tarball(sdk_root, sdk_tar)
                fake_home = root / "zeno-home"
                tc_env = dict(env, ZENO_HOME=str(fake_home))
                inst = json.loads(
                    subprocess.check_output(
                        [exe, "toolchain", "install", sdk_tar, "--name", "pinned-v1", "--json"],
                        env=tc_env,
                    )
                )
                assert inst["status"] == "ok" and inst["activated"] is True, inst
                shim_res = json.loads(
                    subprocess.check_output([exe, "toolchain", "shim", "--json"], env=tc_env)
                )
                shim_exe = Path(shim_res["shim_path"])
                assert shim_exe.is_file(), shim_res
                pinned_proj = root / "pinned-proj"
                pinned_proj.mkdir()
                (pinned_proj / "zeno-toolchain.toml").write_text('[toolchain]\nchannel = "pinned-v1"\n')
                shim_info = json.loads(
                    subprocess.check_output([shim_exe, "toolchain", "info", "--json"], cwd=pinned_proj, env=tc_env)
                )
                assert Path(shim_info["root"]).resolve() == Path(inst["install_dir"]).resolve(), shim_info
                assert shim_info.get("project_pin", "").endswith("zeno-toolchain.toml"), shim_info

            # Verify all 4 hosted modes (debug, debug -g, release, release -g) hit 100% SDK cache with 0 stdlib recompiles,
            # including lazy-parsed stdlib modules (`alloc.json`) read directly from `.zpkg!/sources/src/...`!
            dbg_app = root / "dbg_app.zn"
            dbg_app.write_text(
                "use alloc.json.JsonTextWriter\n"
                "use std.io\n"
                "pub fun main() {\n"
                "    var w = JsonTextWriter.compact(64)\n"
                "    w.beginObject()\n"
                '    w.field("k")\n'
                '    w.string("dbg-ok")\n'
                "    w.endObject()\n"
                "    let out = (move w).finish()\n"
                '    if out.view().contains("dbg-ok") { io.println("dbg-ok") }\n'
                "}\n"
            )
            for rel, gflag, tag in (
                (False, False, "sdk-debug"),
                (False, True, "sdk-debug-g"),
                (True, False, "sdk-release"),
                (True, True, "sdk-release-g"),
            ):
                _, dbg_stats, dbg_bin = build(
                    exe, dbg_app, root / tag, rel, False, debug_info=gflag
                )
                assert (
                    dbg_stats["packages_reused"],
                    dbg_stats["packages_compiled"],
                    dbg_stats["package_objects_compiled"],
                    dbg_stats.get("package_files_parsed", 0),
                ) == (4, 0, 0, 0), (tag, dbg_stats)
                assert subprocess.check_output([dbg_bin], cwd=root).replace(b"\r\n", b"\n") == b"dbg-ok\n"

            # Verify freestanding SDK cache hit with 0 core/alloc recompilation!
            free_app = root / "free_app"
            (free_app / "src").mkdir(parents=True)
            (free_app / "Zeno.toml").write_text(
                f'[package]\nname = "freeConsumer"\nversion = "0.0.0"\n\n'
                f'[target]\ntriple = "{triple}"\nprofile = "freestanding"\n\n'
                f'[allocator]\ndefault = false\n\n'
                f'[panic]\nstrategy = "trap"\nstack = "none"\n\n'
                f'[oom]\nstrategy = "trap"\n\n'
                f'[dependencies]\ncore = "builtin"\nalloc = "builtin"\n'
            )
            (free_app / "src/main.zn").write_text(
                "use core.option.Option\npub fun main() -> I32 {\n"
                "let x: Option<I32> = Some(0)\nmatch x { Some(v) => return v\nNone => return 1 }\n}\n"
            )
            for rel in (False, True):
                _, fstats, _ = build(
                    exe, free_app, root / ("sdk-free-rel" if rel else "sdk-free-dbg"), rel, False
                )
                assert (
                    fstats["packages_reused"],
                    fstats["packages_compiled"],
                    fstats["package_objects_compiled"],
                ) == (3, 0, 0), fstats

        print(
            "PASS: ZPKC v1 LZ4 .zpkg, thin CAS dedup, HTTP remote cache, Ed25519 keygen, "
            "direct lld, tamper detection, app packaging & multi-module res/, and layout-3 SDK"
        )


def verify_app_packaging_and_resources(exe: Path, root: Path, triple: str, env: dict):
    exe_ext = ".exe" if "windows" in triple.lower() else ""
    app_ws = root / "app-res-ws"
    ui_src = app_ws / "uiKit"
    db_src = app_ws / "dbKit"
    my_app = app_ws / "myApp"

    # 1. Library `uiKit` with raw `res/` files + exclude pattern, packaged into single-file `.zpkg`.
    write(
        ui_src,
        "uiKit",
        "library",
        "",
        "use std.res\n"
        'pub fun themeCss() -> String {\n'
        '    match res.getText("uiKit/theme.css") {\n'
        "        Some(s) => return move s\n"
        '        None => return String.from("MISSING_UI")\n'
        "    }\n"
        "}\n",
    )
    with (ui_src / "Zeno.toml").open("a") as f:
        f.write('\n[resources]\nexclude = ["*.tmp"]\n')
    (ui_src / "res").mkdir()
    (ui_src / "res/theme.css").write_text("body[color:#fff]")
    logo_bytes = b"\x89PNG\r\n\x1a\n\x00\x01\x02\x03"
    (ui_src / "res/logo.bin").write_bytes(logo_bytes)
    (ui_src / "res/ignore.tmp").write_text("must-be-excluded")

    vendor_dir = my_app / "vendor"
    vendor_dir.mkdir(parents=True)
    ui_zpkg = vendor_dir / "uiKit.zpkg"
    subprocess.run([exe, "package", ui_src, "-o", ui_zpkg], env=env, check=True)

    ui_entries, ui_meta = read_zpkg_container(ui_zpkg, return_meta=True)
    assert ui_entries.get("res/theme.css") == b"body[color:#fff]", sorted(ui_entries)
    assert ui_entries.get("res/logo.bin") == logo_bytes, sorted(ui_entries)
    assert "res/ignore.tmp" not in ui_entries, sorted(ui_entries)
    # Resources MUST be stored raw (codec == 0, uncompressed) inside `.zpkg`!
    assert ui_meta["codecs"]["res/theme.css"] == 0, ui_meta["codecs"]
    assert ui_meta["codecs"]["res/logo.bin"] == 0, ui_meta["codecs"]
    # Delete `uiKit` sources completely to prove source-free `.zpkg` resource propagation!
    shutil.rmtree(ui_src)

    # 2. Local path library `dbKit` with `res/schema.sql`.
    write(
        db_src,
        "dbKit",
        "library",
        "",
        "use std.res\n"
        "pub fun schemaSql() -> String {\n"
        '    match res.getTextIn("dbKit", "schema.sql") {\n'
        "        Some(s) => return move s\n"
        '        None => return String.from("MISSING_DB")\n'
        "    }\n"
        "}\n"
        "example dbKitResWorksInTests {\n"
        '    expect schemaSql().view() == "CREATE TABLE t(id INT);"\n'
        "    expect res.verifyAll()\n"
        "}\n",
    )
    (db_src / "res").mkdir()
    (db_src / "res/schema.sql").write_text("CREATE TABLE t(id INT);")

    # 2b. Verify `zeno test` works cleanly with multi-module `res/` (path dependency + app res)!
    test_app = app_ws / "testApp"
    (test_app / "src").mkdir(parents=True)
    (test_app / "Zeno.toml").write_text(
        '[package]\nname = "testApp"\nversion = "0.1.0"\nkind = "application"\n'
        '[dependencies]\nstd = "builtin"\n'
        'dbKit = { path = "../dbKit" }\n'
    )
    (test_app / "res").mkdir()
    (test_app / "res/app.txt").write_text("from-test-app")
    (test_app / "src/main.zn").write_text(
        "use std.res\n"
        "use dbKit.lib.schemaSql\n"
        "pub fun main() {}\n"
        "example multiModuleResourcesInTest {\n"
        '    let appOk = match res.appText("app.txt") {\n'
        '        Some(v) => v.view() == "from-test-app"\n'
        "        None => false\n"
        "    }\n"
        "    expect appOk\n"
        '    expect schemaSql().view() == "CREATE TABLE t(id INT);"\n'
        "    expect res.verifyAll()\n"
        "}\n"
    )
    subprocess.run([exe, "test", db_src], env=env, check=True)
    subprocess.run([exe, "test", test_app], env=env, check=True)

    # 3. Root application `myApp` consuming both `uiKit.zpkg` and local `dbKit` plus its own `res/`.
    (my_app / "src").mkdir(parents=True)
    (my_app / "Zeno.toml").write_text(
        '[package]\nname = "myApp"\nversion = "1.0.0"\nkind = "application"\n'
        '[resources]\nexclude = ["*.tmp"]\n'
        '[dependencies]\nstd = "builtin"\n'
        'uiKit = { path = "vendor/uiKit.zpkg" }\n'
        'dbKit = { path = "../dbKit" }\n'
    )
    (my_app / "res").mkdir()
    (my_app / "res/config.toml").write_text("title=hello-zeno")
    (my_app / "res/scratch.tmp").write_text("excluded-app-temp")
    (my_app / "src/main.zn").write_text(
        "use std.io\n"
        "use std.res\n"
        "use uiKit.lib.themeCss\n"
        "use dbKit.lib.schemaSql\n"
        "fun collectSummary() -> String {\n"
        '    let cfg = match res.appText("config.toml") {\n'
        "        Some(s) => move s\n"
        '        None => return String.from("MISSING_CFG")\n'
        "    }\n"
        "    let css = themeCss()\n"
        "    let sql = schemaSql()\n"
        '    let logo = match res.open("uiKit/logo.bin") {\n'
        "        Some(d) => d\n"
        '        None => return String.from("MISSING_LOGO")\n'
        "    }\n"
        "    let v = logo.view()\n"
        "    if v.len() != 12 || v.at(0) != 0x89 || v.at(11) != 0x03 {\n"
        '        return String.from("BAD_LOGO")\n'
        "    }\n"
        '    if res.exists("myApp/scratch.tmp") || res.exists("uiKit/ignore.tmp") {\n'
        '        return String.from("BAD_EXCLUDE")\n'
        "    }\n"
        '    if !res.appExists("config.toml") || res.appList("").len() != 1 || res.list("uiKit/").len() != 2 {\n'
        '        return String.from("BAD_LIST")\n'
        "    }\n"
        "    if !res.verifyAll() {\n"
        '        return String.from("BAD_VERIFY")\n'
        "    }\n"
        '    var out = String.from("APP_RES_OK|")\n'
        "    out.push(cfg.view())\n"
        '    out.push("|")\n'
        "    out.push(css.view())\n"
        '    out.push("|")\n'
        "    out.push(sql.view())\n"
        '    out.push("|logo=")\n'
        "    out.pushFormat(logo.len())\n"
        "    return move out\n"
        "}\n"
        "pub fun main() {\n"
        "    io.println(collectSummary().view())\n"
        "}\n"
    )
    expected_out = b"APP_RES_OK|title=hello-zeno|body[color:#fff]|CREATE TABLE t(id INT);|logo=12\n"

    # 5. `zeno package --dry-run` from `myApp` root plans build/out/<triple>/release/myApp[.exe].
    #    Application packaging rejects `-o` (always outputs under build/out/<triple>/<profile>/).
    bad_app_out = subprocess.run([exe, "package", "-o", root / "customApp"], cwd=my_app, env=env, capture_output=True)
    assert bad_app_out.returncode == 2, (bad_app_out.returncode, bad_app_out.stderr)
    dry = json.loads(
        subprocess.check_output([exe, "package", "--dry-run", "--json"], cwd=my_app, env=env)
    )
    assert dry["status"] == "dry_run" and dry["kind"] == "application" and dry["res_mode"] == "embed", dry
    assert [o["profile"] for o in dry["outputs"]] == ["release"], dry
    expected_rel_exe = my_app / "build/out" / triple / "release" / f"myApp{exe_ext}"
    assert Path(dry["outputs"][0]["path"]).resolve() == expected_rel_exe.resolve(), dry
    assert not (my_app / "build/out").exists(), "app dry-run must not create build/out"

    # 6. Zero-arg `zeno package` (default: release + embed) -> single self-contained lean relocatable binary!
    pkg_embed = json.loads(subprocess.check_output([exe, "package", "--json"], cwd=my_app, env=env))
    assert pkg_embed["status"] == "ok" and pkg_embed["kind"] == "application" and pkg_embed["res_mode"] == "embed", pkg_embed
    assert expected_rel_exe.is_file(), pkg_embed
    assert not (expected_rel_exe.parent / "myApp.zres").exists(), "embed mode must not emit sibling .zres"
    assert not Path(str(expected_rel_exe) + ".dSYM").exists(), "Release package without -g must not emit .dSYM"
    rel_exe_bytes = expected_rel_exe.read_bytes()
    assert b"pub fun themeCss()" not in rel_exe_bytes, "packaged Release app must not embed library dev sources"
    assert b"ZPKX" not in rel_exe_bytes, "packaged Release app must not embed semantic indices"
    iso_embed = root / "isolated-embed"
    iso_embed.mkdir()
    copied_embed = iso_embed / f"relocatedEmbed{exe_ext}"
    shutil.copy2(expected_rel_exe, copied_embed)
    assert subprocess.check_output([copied_embed], cwd=iso_embed).replace(b"\r\n", b"\n") == expected_out

    # 7. `zeno package --debug` -> static relocatable Debug executable with embedded resources (+ .dSYM on macOS)!
    pkg_dbg = json.loads(
        subprocess.check_output([exe, "package", "--debug", "--json"], cwd=my_app, env=env)
    )
    expected_dbg_exe = my_app / "build/out" / triple / "debug" / f"myApp{exe_ext}"
    assert expected_dbg_exe.is_file(), pkg_dbg
    if platform.system() == "Darwin" and shutil.which("dsymutil"):
        assert Path(str(expected_dbg_exe) + ".dSYM").is_dir(), (
            f"macOS Debug packaged app must publish sibling .dSYM: {expected_dbg_exe}"
        )
    iso_dbg = root / "isolated-debug"
    iso_dbg.mkdir()
    copied_dbg = iso_dbg / f"relocatedDebug{exe_ext}"
    shutil.copy2(expected_dbg_exe, copied_dbg)
    assert subprocess.check_output([copied_dbg], cwd=iso_dbg).replace(b"\r\n", b"\n") == expected_out

    # 8. `zeno package --res-mode external --force` -> binary + sibling `<name>.zres` (mmap / MapViewOfFile)!
    pkg_ext = json.loads(
        subprocess.check_output(
            [exe, "package", "--res-mode", "external", "--force", "--json"],
            cwd=my_app,
            env=env,
        )
    )
    assert pkg_ext["status"] == "ok" and pkg_ext["res_mode"] == "external", pkg_ext
    ext_zres = expected_rel_exe.parent / "myApp.zres"
    assert expected_rel_exe.is_file() and ext_zres.is_file(), pkg_ext
    assert Path(pkg_ext["outputs"][0]["res_path"]).resolve() == ext_zres.resolve(), pkg_ext
    zres_entries, zres_meta = read_zpkg_container(ext_zres, return_meta=True)
    assert zres_entries.get(".zeno-res-root") == b"myApp", sorted(zres_entries)
    assert zres_entries.get("myApp/config.toml") == b"title=hello-zeno", sorted(zres_entries)
    assert zres_entries.get("uiKit/theme.css") == b"body[color:#fff]", sorted(zres_entries)
    assert zres_entries.get("dbKit/schema.sql") == b"CREATE TABLE t(id INT);", sorted(zres_entries)
    assert all(c == 0 for c in zres_meta["codecs"].values()), f".zres must be 100% uncompressed: {zres_meta}"

    # Relocate AND rename both executable & sibling `.zres` to prove 100% relocatability!
    iso_ext = root / "isolated-external"
    iso_ext.mkdir()
    renamed_exe = iso_ext / f"customName{exe_ext}"
    renamed_zres = iso_ext / "customName.zres"
    shutil.copy2(expected_rel_exe, renamed_exe)
    shutil.copy2(ext_zres, renamed_zres)
    assert subprocess.check_output([renamed_exe], cwd=iso_ext).replace(b"\r\n", b"\n") == expected_out

    # Tampering with a single byte inside `.zres` MUST fail `verifyAll()`!
    tampered = bytearray(renamed_zres.read_bytes())
    payload_pos = tampered.find(b"hello-zeno")
    assert payload_pos >= 0
    tampered[payload_pos] ^= 0x01
    renamed_zres.write_bytes(bytes(tampered))
    tampered_out = subprocess.check_output([renamed_exe], cwd=iso_ext).replace(b"\r\n", b"\n")
    assert tampered_out == b"BAD_VERIFY\n", f"expected BAD_VERIFY after tampering .zres, got {tampered_out!r}"

    # Missing sibling `.zres` MUST fail binding (`MISSING_CFG`)!
    renamed_zres.unlink()
    missing_out = subprocess.check_output([renamed_exe], cwd=iso_ext).replace(b"\r\n", b"\n")
    assert missing_out == b"MISSING_CFG\n", f"expected MISSING_CFG without sibling .zres, got {missing_out!r}"

    # Explicit `ZENO_RES_FILE` override still works when sibling is absent!
    env_override_out = subprocess.check_output(
        [renamed_exe], cwd=iso_ext, env=dict(os.environ, ZENO_RES_FILE=str(ext_zres))
    ).replace(b"\r\n", b"\n")
    assert env_override_out == expected_out

    # 8b. `zeno package --res-mode external --emit-symbols --archive --force`:
    #     - emits stripped Release binary + sidecar `.dSYM`/`.debug` + `.tar.gz`/`.zip` + `.sha256`
    #     - archive contains ONLY runtime deliverables (exe + `.zres`, NEVER debug symbols)
    #     - library packages reject `--emit-symbols` and `--archive` with exit code 2
    bad_lib_sym = subprocess.run([exe, "package", db_src, "--emit-symbols"], env=env, capture_output=True)
    assert bad_lib_sym.returncode == 2, (bad_lib_sym.returncode, bad_lib_sym.stderr)
    bad_lib_arch = subprocess.run([exe, "package", db_src, "--archive"], env=env, capture_output=True)
    assert bad_lib_arch.returncode == 2, (bad_lib_arch.returncode, bad_lib_arch.stderr)

    pkg_full = json.loads(
        subprocess.check_output(
            [exe, "package", "--res-mode", "external", "--emit-symbols", "--archive", "--force", "--json"],
            cwd=my_app,
            env=env,
        )
    )
    assert pkg_full["status"] == "ok", pkg_full
    full_out = pkg_full["outputs"][0]
    if platform.system() == "Darwin" and shutil.which("dsymutil"):
        sym_path = Path(full_out["symbols_path"])
        assert sym_path.is_dir() and sym_path.name == f"myApp{exe_ext}.dSYM", full_out
        if shutil.which("dwarfdump"):
            dw = subprocess.check_output(["dwarfdump", "--uuid", str(sym_path)], text=True)
            assert "UUID:" in dw, dw
    elif platform.system() == "Linux" and (shutil.which("objcopy") or shutil.which("llvm-objcopy")):
        sym_path = Path(full_out["symbols_path"])
        assert sym_path.is_file() and sym_path.name == f"myApp{exe_ext}.debug", full_out

    arch_path = Path(full_out["archive_path"])
    sha_path = Path(str(arch_path) + ".sha256")
    assert arch_path.is_file() and sha_path.is_file(), full_out
    expected_sha = hashlib.sha256(arch_path.read_bytes()).hexdigest()
    assert sha_path.read_text().strip() == f"{expected_sha}  {arch_path.name}", sha_path.read_text()

    # Extract archive into clean directory: must contain ONLY runtime exe + `.zres` (no `.dSYM`/`.debug`)!
    iso_arch = root / "isolated-archive"
    iso_arch.mkdir()
    if platform.system() == "Windows":
        import zipfile
        with zipfile.ZipFile(arch_path, "r") as zf:
            members = sorted(zf.namelist())
            zf.extractall(iso_arch)
    else:
        import tarfile
        with tarfile.open(arch_path, "r:gz") as tf:
            members = sorted(tf.getnames())
            tf.extractall(iso_arch)
    assert all(".dSYM" not in m and not m.endswith(".debug") and not m.endswith(".pdb") for m in members), members
    assert f"myApp{exe_ext}" in members and "myApp.zres" in members, members
    assert subprocess.check_output([iso_arch / f"myApp{exe_ext}"], cwd=iso_arch).replace(b"\r\n", b"\n") == expected_out

    # 9. Incremental compile performance: editing a resource file MUST NOT invalidate `check`
    #    and MUST compile 0 code CGUs on rebuild!
    inc_cache = root / "app-res-inc-cache"
    inc_bin1 = root / f"inc-bin1{exe_ext}"
    inc_bin2 = root / f"inc-bin2{exe_ext}"
    inc_stats2 = root / "inc-stats2.json"
    subprocess.run(
        [exe, "build", my_app, "--cache-dir", inc_cache, "-o", inc_bin1],
        env=env,
        check=True,
    )
    assert subprocess.check_output([inc_bin1], cwd=root).replace(b"\r\n", b"\n") == expected_out
    subprocess.run([exe, "check", my_app, "--cache-dir", inc_cache], env=env, check=True)

    # Modify ONLY `myApp/res/config.toml` (zero `.zn` edits!)
    (my_app / "res/config.toml").write_text("title=updated-zeno")
    chk_after = subprocess.run(
        [exe, "check", my_app, "--cache-dir", inc_cache, "--explain-rebuild"],
        env=env,
        capture_output=True,
        text=True,
        check=True,
    )
    assert "verified check snapshot" in chk_after.stderr, f"res edit invalidated check snapshot: {chk_after.stderr}"

    subprocess.run(
        [exe, "build", my_app, "--cache-dir", inc_cache, "-o", inc_bin2],
        env=dict(env, ZENO_STATS_JSON=str(inc_stats2)),
        check=True,
    )
    inc_st2 = json.loads(inc_stats2.read_text())
    assert inc_st2["objects_compiled"] == 0, (
        f"editing only res/ must recompile 0 code CGUs, got {inc_st2}"
    )
    expected_updated = b"APP_RES_OK|title=updated-zeno|body[color:#fff]|CREATE TABLE t(id INT);|logo=12\n"
    assert subprocess.check_output([inc_bin2], cwd=root).replace(b"\r\n", b"\n") == expected_updated

    # 9b. External `.zres` version-mismatch binding: swapping v1 exe's sibling `.zres` with a
    #     brand-new VALID v2 `.zres` MUST immediately reject it on open (`MISSING_CFG`)!
    subprocess.run(
        [exe, "package", "--res-mode", "external", "--force"],
        cwd=my_app,
        env=env,
        check=True,
    )
    v2_zres = expected_rel_exe.parent / "myApp.zres"
    shutil.copy2(v2_zres, renamed_zres)
    mismatch_out = subprocess.check_output([renamed_exe], cwd=iso_ext).replace(b"\r\n", b"\n")
    assert mismatch_out == b"MISSING_CFG\n", (
        f"expected v1 exe to reject swapped valid v2 .zres, got {mismatch_out!r}"
    )

    # 10. Direct `lld` + embedded `res.o` link test when host `lld` is available!
    if _detect_host_lld():
        direct_res_env = dict(env, ZENO_LINK_DRIVER="lld")
        _, _, direct_res_bin = build(
            exe, my_app, root / "app-res-direct-lld", False, False, base_env=direct_res_env
        )
        assert subprocess.check_output([direct_res_bin], cwd=root).replace(b"\r\n", b"\n") == expected_updated


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path, required=True)
    verify(parser.parse_args().compiler.resolve())
