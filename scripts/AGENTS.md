# `scripts/` 构建与验收脚本

`scripts/` 提供仓库级的自动化入口，把构建工具、自举链和测试驱动串成可重复的验证流程。脚本只依赖标准工具与 Python 标准库；具体编译、检查和缓存逻辑由编译器本身完成。

## 各部分职责

- **日常自验证 `dev_verify.sh`**：复用本地种子快速构建独立 CLI（`apps/cli`，内含 `compiler/engine` 编译器核心库），执行反向检查、编译器自测与构建流水线回归；`--with-runtime` 按依赖顺序先重建运行时归档再构建链接新运行时的 CLI，适合作为修改后的第一道反馈。
- **隔离 LLVM 工作进程构建 `build_llvm_worker.sh`**：默认以 `--release` 构建隔离的 `apps/llvm-worker` 原生执行子进程（`out/debug/zeno-llvm-worker`，与 `apps/cli` 共享 `compiler` 16-CGU 产物及全局 ThinLTO 缓存；支持 `--debug` 覆盖）并执行 `--probe` 自检。
- **常驻服务回归 `test_daemon.py`**：一站式验证纯 Zeno 多路复用常驻服务 `zeno daemon serve` 与隔离 `zeno-llvm-worker`：零 `libLLVM` 驻留检查、0ms 锁抢主、多工作区并发与 L0 零队头阻塞、Single-Flight 去重、SHM 零拷贝编译与 `SIGKILL` 崩溃自愈、并行 `JitWorkerPool` 与 `test-hit` 故障矩阵、Debug 多态泛型四模式等价、实时 `FRAME_STDERR` 流式回传与 `SIGINT` 取消、统一 `zeno lsp` 共享快照以及 `stdio` 覆盖层会话与 `gc`。
- **自举门禁 `verify_bootstrap.sh`**：从种子编译器出发重建运行时与后续各代编译器，验证运行时/编译器的字节级不动点、零 C++ 依赖和运行时 ABI，再通过全量规格、包测试、示例和构建流水线回归，最后发布引导产物。
- **验收驱动 `run_spec_tests.py`**：按 CLI 契约驱动任意一代编译器运行规格用例、原生包测试（含 `compiler/engine`、`compiler/verifyKernel`、`compiler/verify` 与 `apps/cli`）和示例，汇总通过率，并可比较两代编译器的诊断输出。
- **构建流水线与增量回归 `test_build_pipeline.py` / `test_compiler_incremental_ir.py` / `test_compiled_package.py` / `test_ai_maintenance.py` / `test_ai_tooling.py` / `test_ai_friendliness.py` / `ai_bench_scaffold.py` / `test_lsp_navigation.py` / `test_package_workflow.py` / `test_bridge_and_debug.py` / `eval_ai_tasks.py`**：验证真实项目的增量编译、构建复用、多单元 IR 清单一致性、`.zpkg` 编译包分发、包脚手架与离线 Git 依赖（`new`/`init`/`fetch`/`--frozen`）、确定性 DWARF `-g` 与 `ZENO_BACKTRACE=1`、`@Abi(BridgeC)` C 互操作与头文件生成、AI 维护与语义工具协议（常驻查询、`callers`/`impls`、`suggestions[]`、三方 `preview`、`@Derive(Debug)`、`lsp` 补全/内联提示/CodeLens）、AI 友好度确定性门禁（`query show` 负载预算、CLI 一致性、14 类自解释诊断、标准库 `@NoPanic`/JSON 惯用法，已接入三平台 CI 与 `dev_verify.sh`）与 6 类盲测工作区生成器（`ai_bench_scaffold.py`）、协议级 IDE LSP 导航与全能力门禁（多包单仓、异步读线程合并与取消、单函数体快速重检、UTF-16 中文列编码、链式/LKG 补全、智能自动导入、字段 HIR 精确引用、`implementation`/`signatureHelp`/`workspace/symbol`/`formatting`/`prepareRename`/`rename`/裸契约 CodeLens 与热延迟门禁）及 M2 12 任务校准与可插拔外部 Agent A/B/C 配对评测驱动（`--run-agent --agent-cmd ... --groups A,B,C`）。
- **编译遥测**：分阶段耗时与计数器由编译器原生采集并落盘，脚本只负责触发或读取。

已有兼容编译器时，标准库局部改动直接按[测试指南](../docs/reference/TESTING.md)运行相关用例，无需先构建编译器。

## 设计原则

- 脚本保持薄，产品行为由编译器和库决定；测试逻辑不搬进 shell/Python 里。
- 所有脚本支持 `--help` 查看参数；默认使用临时或 `out/`/`build/` 下的缓存，避免污染工作区。
- 完整自举验证以确定性为前提，脚本发现和排序必须稳定；跨代对比只比较可复现的输出。

具体流程见 [reference/TESTING.md](../docs/reference/TESTING.md)、[reference/CLI_CONTRACT.md](../docs/reference/CLI_CONTRACT.md) 与 [reference/PERFORMANCE.md](../docs/reference/PERFORMANCE.md)。
