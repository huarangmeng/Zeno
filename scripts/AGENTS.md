# `scripts/` AI 指南（自举验证与规格测试驱动）

`scripts/` 包含全仓的自动化构建与验收脚本，均零外部第三方依赖（仅需 Bash、`clang`/`clang++`、`ar`、`nm` 与 Python 3 标准库）。

## 1. `verify_bootstrap.sh`（零 C++ 双不动点自举门禁）

执行 6 步自举链路并强制检验 5 项门禁：
```text
[1/6] seed (或 archive/stage0 冷启动) ──▶ zeno1
[2/6] zeno1 ──▶ runtime1.ll + libzeno-runtime1.a
[3/6] zeno1 + libzeno-runtime1.a ──▶ compiler2.ll + zeno2 (零 C++)
[4/6] zeno2 ──▶ runtime2.ll + libzeno-runtime2.a
[5/6] zeno2 + libzeno-runtime2.a ──▶ compiler3.ll + zeno3 (零 C++)
[6/6] 门禁断言：
      1) cmp runtime1.ll runtime2.ll            (运行时字节级不动点)
      2) cmp compiler2.ll compiler3.ll          (编译器字节级不动点)
      3) otool -L / ldd 无 libc++ / libstdc++   (零 C++ 依赖)
      4) tests/runtime/run_smoke.sh libzeno-runtime2.a (106 符号 + 4/4 测试)
      5) zeno2 与 zeno3 均通过 84/84 spec+examples 且 tests/spec JSON 诊断字节一致
```

常用参数与自动探测规则：
- `--from-stage0`：忽略本地种子，从 `archive/stage0/` 冷启动构建 `zeno0`（有 `cmake` 走 CMake，无 `cmake` 自动回退为 `clang++` 并行编译）。
- `--seed PATH` / `--seed-runtime PATH`：指定已有种子编译器和运行时静态库；未指定时按顺序探测 `$ZENO_SEED`/`$ZENO0` → `~/.zeno/bootstrap/zeno` → `out/release/zeno` → `out/bootstrap/zeno2`，均不存在则自动从 `archive/stage0/` 冷启动。
- `--skip-spec`：只验双不动点、零 C++ 链接与运行时测试，跳过 84 项 spec 回归（日常快速自举验证推荐）。
- `--install-seed`：验收通过后将零 C++ `zeno2` 与 `libzeno-runtime2.a` 固化到 `~/.zeno/bootstrap/`，避免清空 `out/` 后再次触发 C++ 冷启动。
- `--out DIR`：产物目录（默认 `out/bootstrap`）；`--compiler DIR` / `--runtime DIR` 可覆盖源码包目录。
- `ZENO_LLVM_CLANG`：未设时自动优先选择 `/opt/homebrew/opt/llvm@22/bin/clang` → `/usr/local/opt/llvm@22/bin/clang` → `clang-22` → `clang`。

## 2. `dev_verify.sh`（零 C++ 日常快速验证）

日常改编译器/标准库时使用，**绝不触发 C++ `archive/stage0` 冷启动**，直接复用已有零 C++ 种子（`out/bootstrap/zeno2` → `~/.zeno/bootstrap/zeno` → `out/release/zeno`）做单趟构建（默认 `-O0` 秒级迭代）和定向测试：

```sh
# 1. 仅用种子快速 check compiler
scripts/dev_verify.sh --check-only

# 2. 单趟构建 out/dev/zeno 并运行指定包/文件测试（支持 --filter）
scripts/dev_verify.sh --test lib/zeno/alloc --test lib/zeno/core
scripts/dev_verify.sh --test compiler --filter zeno.resolve

# 3. 单趟构建并跑指定分类规格测试
scripts/dev_verify.sh --spec --category compile-pass --filter stdlib

# 4. 改了 runtime/ 时顺带重编纯 Zeno 运行时并跑 4/4 烟雾测试
scripts/dev_verify.sh --with-runtime
```

## 3. `run_spec_tests.py`（跨代统一规格测试驱动）

按 [docs/CLI_CONTRACT.md](../docs/CLI_CONTRACT.md) 驱动任意一代 `zeno` 二进制验收 `tests/spec/`（74 项）与 `examples/`（10 项）。

常用参数：
```sh
ZENO_RUNTIME_LIB=out/bootstrap/libzeno-runtime2.a python3 scripts/run_spec_tests.py \
  --compiler out/bootstrap/zeno2 \
  [--category compile-pass|compile-fail|manifest-pass|manifest-fail|package-fail|codegen-pass|codegen-fail|incremental-pass|incremental-fail|examples] \
  [--filter TEXT] [--exclude TEXT] [--no-examples] \
  [--diff-compiler out/bootstrap/zeno3] [--report out/report.json] [--json] [--timeout 120]
```

关键行为：
- 若未设置环境变量 `ZENO_CACHE_DIR`，脚本自动创建并在退出时清理临时缓存目录，不会污染仓库。
- `--diff-compiler` 会运行第二个编译器并逐用例比对 `tests/spec/` 的退出码与 JSON 诊断 stdout SHA-256。
- 退出码：`0` 全部通过、`1` 存在失败或跨代差分不一致、`2` 参数错误或未发现用例。
