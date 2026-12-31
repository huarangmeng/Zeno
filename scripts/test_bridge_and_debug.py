#!/usr/bin/env python3
"""End-to-end verification for Milestone 2 (FullDebug DWARF, Release ThinLTO !dbg,
macOS .dSYM + real LLDB cross-package .zpkg debugging, ZENO_BACKTRACE) and
Milestone 3 (@Abi(BridgeC) real C caller + deterministic C header generation)."""

from __future__ import annotations

import argparse
import json
import os
import platform
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


def run(cmd: list[str], cwd: Path | None = None, env: dict[str, str] | None = None, check: bool = True) -> subprocess.CompletedProcess[str]:
    merged = os.environ.copy()
    merged["ZENO_DAEMON_NESTED"] = "1"
    if env:
        merged.update(env)
    proc = subprocess.run(cmd, cwd=str(cwd) if cwd else None, env=merged, text=True, capture_output=True)
    if check and proc.returncode != 0:
        raise AssertionError(
            f"command failed ({proc.returncode}): {' '.join(cmd)}\nstdout:\n{proc.stdout}\nstderr:\n{proc.stderr}"
        )
    return proc


def find_clang() -> str:
    for cand in (
        os.environ.get("ZENO_LLVM_CLANG", ""),
        "/opt/homebrew/opt/llvm@23/bin/clang",
        "/opt/homebrew/opt/llvm/bin/clang",
        shutil.which("clang") or "",
    ):
        if cand and Path(cand).is_file():
            return cand
    raise RuntimeError("clang not found")


def find_dwarfdump() -> str:
    for cand in (
        "/opt/homebrew/opt/llvm@23/bin/llvm-dwarfdump",
        "/opt/homebrew/opt/llvm/bin/llvm-dwarfdump",
        shutil.which("llvm-dwarfdump") or "",
        shutil.which("dwarfdump") or "",
    ):
        if cand and Path(cand).is_file():
            return cand
    return ""


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--compiler", required=True)
    args = parser.parse_args()
    compiler = str(Path(args.compiler).resolve())
    clang = find_clang()

    with tempfile.TemporaryDirectory(prefix="zeno-bridge-debug-") as tmp:
        d = Path(tmp)

        # ------------------------------------------------------------------
        # 1. Milestone 2: Deterministic FullDebug & Release LineTablesOnly IR
        # ------------------------------------------------------------------
        ll1 = d / "hello1.ll"
        ll2 = d / "hello2.ll"
        rel_ll = d / "hello_rel.ll"
        run([compiler, "build", "examples/hello.zn", "-g", "--emit", "llvm-ir", "-o", str(ll1)])
        run([compiler, "build", "examples/hello.zn", "-g", "--emit", "llvm-ir", "-o", str(ll2)])
        run([compiler, "build", "examples/hello.zn", "--release", "--emit", "llvm-ir", "-o", str(rel_ll)])
        t1 = ll1.read_text(encoding="utf-8")
        t2 = ll2.read_text(encoding="utf-8")
        trel = rel_ll.read_text(encoding="utf-8")
        assert t1 == t2, "DWARF LLVM IR must be byte-identical across runs"
        assert "!DICompileUnit(" in t1 and "!DISubprogram(" in t1 and "!DILocation(" in t1
        assert "emissionKind: FullDebug" in t1, "Debug LLVM IR must emit FullDebug metadata"
        assert "!DIBasicType(" in t1 and "!DILocalVariable(" in t1 and "#dbg_declare(" in t1, (
            "Debug LLVM IR must include DWARF types, local variables, and #dbg_declare"
        )
        assert 'directory: "."' in t1
        assert "/Users/" not in t1 and "/var/folders/" not in t1, "host path leaked into DWARF IR"
        assert "!DICompileUnit(" not in trel and "!DILocation(" not in trel, (
            "Default Release LLVM IR must stay pure without !dbg metadata"
        )

        dbg_exe = d / "hello-dbg"
        run([compiler, "build", "examples/hello.zn", "-g", "-o", str(dbg_exe)])
        assert "Hello, Zeno!" in run([str(dbg_exe)]).stdout
        if platform.system() == "Darwin" and shutil.which("dsymutil"):
            assert Path(str(dbg_exe) + ".dSYM").is_dir(), "macOS Debug build must emit sibling .dSYM"

        # ------------------------------------------------------------------
        # 2. Milestone 2: ZENO_BACKTRACE=1 opt-in vs default stack=none
        # ------------------------------------------------------------------
        panic_pkg = d / "panicApp"
        (panic_pkg / "src").mkdir(parents=True)
        (panic_pkg / "Zeno.toml").write_text(
            '[package]\nname = "panicApp"\nversion = "0.1.0"\nkind = "application"\n\n'
            '[dependencies]\ncore = "builtin"\nalloc = "builtin"\nstd = "builtin"\n\n'
            '[target]\nprofile = "hosted"\n\n[allocator]\ndefault = true\nsymbol = "std.alloc.system"\n\n'
            '[panic]\nstrategy = "abort"\nstack = "none"\n\n[oom]\nstrategy = "abort"\n',
            encoding="utf-8",
        )
        (panic_pkg / "src/main.zn").write_text(
            'pub fun boom() -> I32 {\n    panic("panic-bt-check")\n}\n'
            'pub fun main() -> I32 {\n    return boom()\n}\n',
            encoding="utf-8",
        )
        panic_bin = d / "panic-bin"
        run([compiler, "build", str(panic_pkg), "-g", "-o", str(panic_bin)])
        clean_env = {k: v for k, v in os.environ.items() if k != "ZENO_BACKTRACE"}
        r_def = subprocess.run([str(panic_bin)], env=clean_env, text=True, capture_output=True)
        assert r_def.returncode != 0 and "panic-bt-check" in r_def.stderr
        assert "stack frames:" not in r_def.stderr, r_def.stderr

        r_bt = subprocess.run([str(panic_bin)], env={**clean_env, "ZENO_BACKTRACE": "1"}, text=True, capture_output=True)
        assert r_bt.returncode != 0 and "panic-bt-check" in r_bt.stderr
        assert "stack frames:" in r_bt.stderr and "frame #0" in r_bt.stderr, r_bt.stderr

        # ------------------------------------------------------------------
        # 3. Milestone 3: @Abi(BridgeC) + deterministic C Header + real C caller
        # ------------------------------------------------------------------
        bridge_src = Path("examples/bridgeExport.zn").resolve()
        hdr1 = d / "bridge1.h"
        hdr2 = d / "bridge2.h"
        obj = d / "bridge.o"
        run([compiler, "build", str(bridge_src), "--emit", "c-header", "-o", str(hdr1)])
        run([compiler, "build", str(bridge_src), "--emit", "obj", "-o", str(obj), "--c-header", str(hdr2)])
        h1 = hdr1.read_text(encoding="utf-8")
        h2 = hdr2.read_text(encoding="utf-8")
        assert h1 == h2, "generated C headers must be deterministic"
        assert "ZenoOption_uint8_t" in h1 and "ZenoResult_int32_t_int32_t" in h1
        assert "void zenoFirst(const uint8_t* data_ptr, size_t data_len, ZenoOption_uint8_t* out);" in h1
        assert "size_t zenoTextByteLen(const uint8_t* text_ptr, size_t text_len);" in h1
        assert "void zenoDivide(int32_t lhs, int32_t rhs, ZenoResult_int32_t_int32_t* out);" in h1

        # Build & run a real C test harness calling the generated BridgeC wrappers
        c_main = d / "caller.c"
        c_main.write_text(
            f'#include <assert.h>\n#include <stdint.h>\n#include <stdio.h>\n#include <string.h>\n'
            f'#include "{hdr2.name}"\n\n'
            'int main(int argc, char** argv) {\n'
            '    if (argc > 1 && strcmp(argv[1], "bad-utf8") == 0) {\n'
            '        const uint8_t bad[2] = { 0xFF, 0xFE };\n'
            '        (void)zenoTextByteLen(bad, 2);\n'
            '        return 0;\n'
            '    }\n'
            '    /* Option<U8>: Some */\n'
            '    const uint8_t bytes[3] = { 42, 7, 9 };\n'
            '    ZenoOption_uint8_t opt = { 0, 0xCC };\n'
            '    zenoFirst(bytes, 3, &opt);\n'
            '    assert(opt.is_some == 1 && opt.value == 42);\n'
            '    /* Option<U8>: None (active payload untouched) */\n'
            '    ZenoOption_uint8_t empty_opt = { 9, 0x55 };\n'
            '    zenoFirst(NULL, 0, &empty_opt);\n'
            '    assert(empty_opt.is_some == 0 && empty_opt.value == 0x55);\n'
            '    /* Text valid UTF-8 (ASCII + multi-byte) */\n'
            '    const char* utf8 = "hi\\xE4\\xB8\\xAD";\n'
            '    assert(zenoTextByteLen((const uint8_t*)utf8, 5) == 5);\n'
            '    assert(zenoTextByteLen(NULL, 0) == 0);\n'
            '    /* Result<I32, I32>: Ok and Err */\n'
            '    ZenoResult_int32_t_int32_t res_ok = { 0, 0, 999 };\n'
            '    zenoDivide(42, 6, &res_ok);\n'
            '    assert(res_ok.is_ok == 1 && res_ok.ok == 7 && res_ok.err == 999);\n'
            '    ZenoResult_int32_t_int32_t res_err = { 1, 777, 0 };\n'
            '    zenoDivide(10, 0, &res_err);\n'
            '    assert(res_err.is_ok == 0 && res_err.err == -1 && res_err.ok == 777);\n'
            '    printf("C_BRIDGE_OK\\n");\n'
            '    return 0;\n'
            '}\n',
            encoding="utf-8",
        )
        c_exe = d / "c_caller"
        rt_archive = Path("out/debug/libzeno-runtime.a").resolve()
        run([clang, "-std=c99", "-Wall", "-Wextra", "-Werror", f"-I{d}", str(c_main), str(obj), str(rt_archive), "-o", str(c_exe)])
        c_out = run([str(c_exe)]).stdout.strip()
        assert c_out == "C_BRIDGE_OK", c_out

        # Invalid UTF-8 passed to BridgeC Text parameter MUST trap cleanly (non-zero exit)
        bad_proc = subprocess.run([str(c_exe), "bad-utf8"], text=True, capture_output=True)
        assert bad_proc.returncode != 0, "invalid UTF-8 passed to BridgeC Text must trap!"

        # Also check that examples/bridgeExport.zn itself passes `zeno test` directly on Zeno side
        run([compiler, "test", str(bridge_src)])

        # ------------------------------------------------------------------
        # 4. Cross-package .zpkg Debug (LLDB: breakpoints, step, bt, params & locals)
        #    + 100% `-g` object cache reuse + Release `-g` ThinLTO line/inline recovery
        # ------------------------------------------------------------------
        math_src = d / "producer" / "mathKit"
        (math_src / "src").mkdir(parents=True)
        (math_src / "Zeno.toml").write_text(
            '[package]\nname = "mathKit"\nversion = "1.0.0"\nkind = "library"\n\n'
            '[dependencies]\nstd = "builtin"\n',
            encoding="utf-8",
        )
        (math_src / "src/ops.zn").write_text(
            "pub struct Vec2 {\n"
            "    pub x: I32\n"
            "    pub y: I32\n"
            "}\n\n"
            "pub fun computePoint(scale: I32, mut acc: I32, pt: Vec2) -> I32 {\n"
            "    let doubled = scale *% 2\n"
            "    let shifted = Vec2 { x: pt.x +% 1, y: pt.y +% 2 }\n"
            "    acc +%= doubled +% shifted.x +% shifted.y\n"
            "    return acc\n"
            "}\n",
            encoding="utf-8",
        )
        dbg_app = d / "dbgApp"
        (dbg_app / "src").mkdir(parents=True)
        (dbg_app / "vendor").mkdir(parents=True)
        math_zpkg = dbg_app / "vendor" / "mathKit.zpkg"
        run([compiler, "package", str(math_src), "-o", str(math_zpkg)])
        # Delete producer sources completely so downstream MUST debug purely from mathKit.zpkg!
        shutil.rmtree(d / "producer")

        (dbg_app / "Zeno.toml").write_text(
            '[package]\nname = "dbgApp"\nversion = "0.1.0"\nkind = "application"\n\n'
            '[dependencies]\nstd = "builtin"\nmathKit = { path = "vendor/mathKit.zpkg" }\n',
            encoding="utf-8",
        )
        (dbg_app / "src/main.zn").write_text(
            "use std.fs\n"
            "use std.io\n"
            "use mathKit.ops.{Vec2, computePoint}\n\n"
            "pub fun main() {\n"
            "    let origin = Vec2 { x: 10, y: 20 }\n"
            "    var total: I32 = 5\n"
            "    let ans = computePoint(7, mut total, origin)\n"
            '    let probe = fs.exists("/nonexistent-zeno-lldb-probe")\n'
            "    if ans == 52 && total == 52 && !probe {\n"
            '        io.println("LLDB_ZPKG_OK")\n'
            "    }\n"
            "}\n",
            encoding="utf-8",
        )

        # 4a. Debug build & `-g` build MUST share 100% of compiled objects!
        shared_cache = d / "dbg-shared-cache"
        dbg_bin_1 = d / "dbg_app_1"
        dbg_bin_2 = d / "dbg_app_2"
        st1_file = d / "st1.json"
        st2_file = d / "st2.json"
        run(
            [compiler, "build", str(dbg_app), "--cache-dir", str(shared_cache), "-o", str(dbg_bin_1)],
            env={"ZENO_STATS_JSON": str(st1_file)},
        )
        run(
            [compiler, "build", str(dbg_app), "-g", "--cache-dir", str(shared_cache), "-o", str(dbg_bin_2)],
            env={"ZENO_STATS_JSON": str(st2_file)},
        )
        st1 = json.loads(st1_file.read_text(encoding="utf-8"))
        st2 = json.loads(st2_file.read_text(encoding="utf-8"))
        assert st1["packages_reused"] >= 1, st1
        assert st2["objects_compiled"] == 0 and st2["package_objects_compiled"] == 0, (
            f"enabling -g on warm Debug cache must reuse 100% of objects, got {st2}"
        )
        assert "LLDB_ZPKG_OK" in run([str(dbg_bin_2)]).stdout

        # 4b. Release build MUST reuse precompiled .zpkg pure bitcode through ThinLTO & emit NO .dSYM!
        rel_cache = d / "rel-cache"
        rel_bin = d / "rel_app"
        rel_st_file = d / "rel_st.json"
        run(
            [compiler, "build", str(dbg_app), "--release", "--cache-dir", str(rel_cache), "-o", str(rel_bin)],
            env={"ZENO_STATS_JSON": str(rel_st_file)},
        )
        rel_st = json.loads(rel_st_file.read_text(encoding="utf-8"))
        assert rel_st["packages_reused"] >= 1, rel_st
        assert "LLDB_ZPKG_OK" in run([str(rel_bin)]).stdout
        assert not Path(str(rel_bin) + ".dSYM").exists(), "Default Release build must not emit .dSYM"

        if platform.system() == "Darwin" and shutil.which("dsymutil") and shutil.which("lldb"):
            assert Path(str(dbg_bin_2) + ".dSYM").is_dir(), "Debug app .dSYM missing"
            # Verify Debug `.dylib` siblings also carry `.dSYM` bundles when dynamic debug linking is active!
            dylibs = [
                p
                for p in shared_cache.rglob("libzeno_pkg_*.dylib")
                if not any(part.endswith(".dSYM") for part in p.parts)
            ]
            for dylib in dylibs:
                assert Path(str(dylib) + ".dSYM").is_dir(), f"missing sibling .dSYM for {dylib}"

            # Real LLDB batch session: cross-package breakpoints (app + precompiled mathKit.zpkg + std),
            # backtrace, single-stepping, AND parameter + local variable inspection!
            lldb_proc = run(
                [
                    "lldb",
                    "--batch",
                    "-o", "breakpoint set --file ops.zn --line 9",
                    "-o", "breakpoint set --file fs.zn --line 315",
                    "-o", "run",
                    "-o", "bt 4",
                    "-o", "frame variable",
                    "-o", "next",
                    "-o", "frame variable acc",
                    "-o", "continue",
                    "-o", "bt 4",
                    "-o", "continue",
                    str(dbg_bin_2),
                ]
            )
            lldb_out = lldb_proc.stdout
            assert "ops.zn:9" in lldb_out, f"did not stop at mathKit.zpkg breakpoint:\n{lldb_out}"
            assert "computePoint" in lldb_out and "zeno_dbgApp_main_main" in lldb_out, f"missing cross-package backtrace:\n{lldb_out}"
            assert "scale = 7" in lldb_out, f"missing parameter `scale = 7`:\n{lldb_out}"
            assert "doubled = 14" in lldb_out, f"missing local `doubled = 14`:\n{lldb_out}"
            assert "x = 10" in lldb_out and "y = 20" in lldb_out, f"missing struct param `pt`:\n{lldb_out}"
            assert "x = 11" in lldb_out and "y = 22" in lldb_out, f"missing struct local `shifted`:\n{lldb_out}"
            assert "acc = 52" in lldb_out, f"mut param `acc` did not update to 52 after `next`:\n{lldb_out}"
            assert "zeno_std_fs_exists" in lldb_out and "fs.zn:315" in lldb_out, f"did not hit std.fs.exists breakpoint:\n{lldb_out}"
            assert "/nonexistent-zeno-lldb-probe" in lldb_out, f"missing Text parameter value in std.fs.exists:\n{lldb_out}"
            assert "LLDB_ZPKG_OK" in lldb_out, f"program did not complete cleanly under LLDB:\n{lldb_out}"

    print(
        "test_bridge_and_debug: PASS (FullDebug & pure Release ThinLTO, LLDB cross-.zpkg+std breakpoints/step/bt/vars, "
        "ZENO_BACKTRACE=1, BridgeC C caller + UTF-8 trap + C header)"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
