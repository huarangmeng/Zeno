# `scripts/` AI 指南（自举验证与规格测试驱动）

`scripts/` 包含全仓的自动化构建与验收脚本，均零外部第三方依赖（仅需 Bash、`clang`/`clang++`、`ar`、`nm` 与 Python 3 标准库）。

## 1. `verify_bootstrap.sh`（双不动点自举门禁）

中间各代产物收拢在 `out/bootstrap/stages/`，默认使用 `-O0` 执行 6 步自举链路与门禁以加快本地验证；显式 `--release` 时才以 `-Oz` 构建并发布优化产物。验收通过后原子发布无后缀成品 **`out/bootstrap/zeno`** 与 **`out/bootstrap/libzeno-runtime.a`**：
```text
[1/6] seed (纯 Zeno 预置种子) ──▶ stages/zeno1
[2/6] stages/zeno1 ──▶ stages/runtime1.ll + stages/libzeno-runtime1.a
[3/6] stages/zeno1 + libzeno-runtime1.a ──▶ stages/compiler2.ll + stages/zeno2 (零 C++)
[4/6] stages/zeno2 ──▶ stages/runtime2.ll + stages/libzeno-runtime2.a
[5/6] stages/zeno2 + libzeno-runtime2.a ──▶ stages/compiler3.ll + stages/zeno3 (零 C++)
[6/6] 门禁断言：
      1) cmp runtime1.ll runtime2.ll              (运行时字节级不动点)
      2) cmp compiler2.ll compiler3.ll            (编译器字节级不动点)
      3) otool -L / ldd 无 libc++ / libstdc++     (零 C++ 依赖)
      4) tests/runtime/run_smoke.sh (83 符号 + 4/4 运行时烟雾测试)
      5) zeno test compiler (编译器自身全部白盒单元测试)
      6) test_build_pipeline.py（并发跑全部增量、产物校验、公开摘要、对象/查询缓存与 P2.1/P2.2 回归）
      7) zeno2 通过全量 spec+package-tests+examples（默认并发 `min(8, nproc)`；加 `--compare-spec` 时额外用 zeno3 再跑一遍并做跨代 JSON 字节差分）
      ──▶ 发布无后缀产物：out/bootstrap/zeno + out/bootstrap/libzeno-runtime.a
```

常用参数与自动探测规则：
- `--seed PATH` / `--seed-runtime PATH`：指定已有纯 Zeno 种子编译器和运行时静态库；未指定时按顺序探测 `$ZENO_SEED` → `~/.zeno/bootstrap/zeno` → `out/bootstrap/zeno` → `out/release/zeno`，均不存在则报错退出（退出码 2）。
- `--skip-spec`：只验双不动点、零 C++ 链接、运行时测试、编译器自测与流水线回归，跳过全量规格与示例回归。
- `--compare-spec`：额外使用 `zeno3` 复跑全量 `run_spec_tests.py` 并比对 `zeno2` 与 `zeno3` 的 JSON 诊断 SHA-256（默认已由 `compiler2.ll == compiler3.ll` 与 `runtime1.ll == runtime2.ll` 证明字节级等价，故只跑一趟以节省约一半时间）。
- `--jobs N` / `ZENO_SPEC_JOBS`：控制规格回归与流水线回归并发数（默认自动取 `min(8, CPU 核数)`）。
- `--release`：全部阶段使用 `--release`（clang `-Oz`）构建，用于发布优化产物或种子；默认本地验证使用 `-O0`（阶段 2–5 单趟发射 `.ll` 后直接 `clang` 编译/链接，消除重复前端与后端编译，并并发执行阶段 6 四组独立测试门禁）。
- `--install-seed`：验收通过后将无后缀 `zeno` 与 `libzeno-runtime.a` 固化到 `~/.zeno/bootstrap/`，用于刷新本地种子，确保清空 `out/` 后仍可复用。
- `--out DIR`：产物目录（默认 `out/bootstrap`）；`--compiler DIR` / `--runtime DIR` 可覆盖源码包目录。
- `--spec-timeout SEC`：设置两代编译器跑全量规格时的单命令时限（默认 120 秒）；慢机器可提高时限，仍执行全部用例和诊断一致性检查。
- `ZENO_LLVM_CLANG`：未设时自动优先选择 `/opt/homebrew/opt/llvm@23/bin/clang` → `/usr/local/opt/llvm@23/bin/clang` → `clang-23` → `clang`。

## 2. `dev_verify.sh`（L0/L1：日常快速自验证）

日常改编译器/标准库/运行时使用，直接复用本地种子（`out/bootstrap/zeno` → `~/.zeno/bootstrap/zeno` → `out/release/zeno`）做单趟 `-O0` 构建与自验证，不触发完整自举重建；需要优化产物时显式加 `--release`（`-Oz`）：

```sh
# L0：仅用种子快速 check compiler
scripts/dev_verify.sh --check-only

# L1（默认）：单趟构建 out/dev/zeno + 新编译器反向 check compiler + 58/58 编译器自测
#              并运行真实增量/构建复用/公开摘要端到端回归
scripts/dev_verify.sh
scripts/dev_verify.sh --self-build            # 额外让 out/dev/zeno 自编译发射 out/dev/self.ll
scripts/dev_verify.sh --no-pipeline           # 定向测试时跳过端到端回归（--test/--spec 默认跳过）

# 定向包/文件测试（支持 --filter）
scripts/dev_verify.sh --test lib/zeno/alloc --test lib/zeno/core
scripts/dev_verify.sh --test compiler --filter zeno.resolve

# 指定分类测试（package-tests 会依次运行 compiler/runtime/core/alloc/std 包级测试）
scripts/dev_verify.sh --spec --category package-tests --filter core

# 改了 lib/zeno/runtime/ 时顺带重编纯 Zeno 运行时并跑 4/4 烟雾测试
scripts/dev_verify.sh --with-runtime
```

## 3. `run_spec_tests.py`（跨代统一规格测试驱动）

默认按 `min(8, CPU 核数)` 自动并行运行独立用例（传 `--jobs 1` 可强制串行）；自举门禁可用 `--jobs N` 或 `ZENO_SPEC_JOBS=N` 覆盖。报告仍按用例发现顺序输出。

按 [docs/CLI_CONTRACT.md](../docs/CLI_CONTRACT.md) 驱动任意 `zeno` 二进制验收 `tests/spec/`（261 项，含 `context-query` 与 `patch-preview`）、包级测试（5 项：`compiler`/`runtime`/`core`/`alloc`/`std`）与 `examples/`（18 项）。

常用参数：
```sh
python3 scripts/run_spec_tests.py \
  --compiler out/bootstrap/zeno \
  [--category compile-pass|compile-fail|panic|manifest-pass|manifest-fail|package-fail|codegen-pass|codegen-fail|incremental-pass|incremental-fail|context-query|patch-preview|package-tests|examples] \
  [--filter TEXT] [--exclude TEXT] [--no-examples] \
  [--diff-compiler out/bootstrap/stages/zeno3] [--report out/report.json] [--json] [--timeout 120]
```

关键行为：
- 若未设置环境变量 `ZENO_CACHE_DIR`，脚本自动创建并在退出时清理临时缓存目录，不会污染仓库。
- `package-tests` 分类对每个包执行 `zeno test <pkg> --diagnostic-format json`，同时覆盖该包 `src/` 白盒 `example` 与同级 `tests/**/*.zn` 黑盒测试。
- `context-query` / `patch-preview` 采用 `protocol-dir` 夹具（目录内 `case.json` 定义步骤与断言）；`patch-preview` 的 `--run-affected` 在 `out/preview-tmp/` 临时工作区运行受影响示例，不覆写源码或正式缓存。
- `--diff-compiler` 会运行第二个编译器并逐用例比对 `tests/spec/` 的退出码与 JSON 诊断 stdout SHA-256。
- 退出码：`0` 全部通过、`1` 存在失败或跨代差分不一致、`2` 参数错误或未发现用例。

## 4. 内建编译遥测（已替代原 `perf_baseline.py`）

编译器现已原生在每次 `build`/`check`/`api`/`test` 编译时采集细粒度分阶段耗时与计数器，并按域自动落盘到 `<buildRoot>/stats/build-last.{json,txt}`（默认 `<root>/build/stats/`）与 `<queryRoot>/stats/query-last.{json,txt}`（默认 `~/.zeno/cache/stats/`）；不再通过外部脚本解析 stderr 产出编译数据。常用查看方式：

```sh
# 实时输出摘要并写入指定 JSON
out/bootstrap/zeno build compiler --stats --stats-json out/dev/stats.json -o out/dev/zeno
out/bootstrap/zeno check compiler --changed --stats

# 查询最近一次编译/检查的完整分阶段 JSON / 文本遥测
out/bootstrap/zeno stats compiler --scope build --format json
out/bootstrap/zeno stats compiler --scope query --format text
```
