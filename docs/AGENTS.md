# `docs/` AI 指南（语言规范、冻结设计与工程契约索引）

`docs/` 存放 Zeno v0.3 的 20 篇权威规范与工程文档。**遇到语义分歧或设计边界问题时，先按任务类型定位对应文档，避免凭猜测改代码。**

## 按任务类型快速查表

| 你正在处理什么任务？ | 首选文档 |
| --- | --- |
| 确认冻结设计边界、修改规则的同步条件 | [DESIGN_AUDIT.md](DESIGN_AUDIT.md) |
| 语法细节、优先级、换行、注解、文档注释 | [GRAMMAR.md](GRAMMAR.md) · [SPEC.md](SPEC.md) |
| 所有权、`move`/`mut`、`view struct`、借用返回 `from`、容器视图失效、`Interior<T>` | [SAFETY.md](SAFETY.md) |
| `@Pure`/`@NoAlloc`/`@NoPanic`/`@May`/`@Requires`/`@Ensures`、事实系统、`hole(name)`、`Zeno.api` | [CONTRACTS.md](CONTRACTS.md) |
| 模块路径、小驼峰规则、`use`、可见性、接口/实现查重 | [MODULES.md](MODULES.md) |
| `Zeno.toml` 字段、profile、`[trust]`、panic/oom 策略 | [MANIFEST.md](MANIFEST.md) |
| 工作区、`Zeno.lock`、依赖图、离线/远程边界 | [PACKAGE.md](PACKAGE.md) |
| 标准库 API、`core`/`alloc`/`std` 分层、Prelude、`MapSlot`/`Table<K, V>` | [STDLIB.md](STDLIB.md) |
| `Send`/`Sync`、`MutexGuard`、`Future`/`async`/`await`、任务取消 | [CONCURRENCY.md](CONCURRENCY.md) |
| `const fun` 与编译期求值边界 | [COMPTIME.md](COMPTIME.md) |
| 增量失效、共享缓存键、诊断 `schemaVersion: 1` JSON 协议 | [COMPILATION.md](COMPILATION.md) |
| HIR/MIR 边界与验证、类型布局 `@Layout`、`CachePadded` | [IR.md](IR.md) · [LAYOUT.md](LAYOUT.md) |
| `trust extern "C"`、`@Export`、`@Abi(C|BridgeC)` 与 C 边界 | [FFI.md](FFI.md) |
| CLI 子命令、退出码、JSON Lines 流与 `run_spec_tests.py` 契约 | [CLI_CONTRACT.md](CLI_CONTRACT.md) |
| 自举架构、双不动点验收与 staged 延后特性边界（`E9001`–`E9003`） | [BOOTSTRAP.md](BOOTSTRAP.md) · [SELF_HOSTING.md](SELF_HOSTING.md) |
| 测试分类与性能验收目标 | [TESTING.md](TESTING.md) · [PERFORMANCE.md](PERFORMANCE.md) |

## 阅读历史文档时的路径校准提示

部分演进期记录（如 `BOOTSTRAP.md` 底部旧阶段列表、`SELF_HOSTING.md`、`CLI_CONTRACT.md` 第 5 节、`TESTING.md`）仍保留自举迁移前的历史路径和旧计数，当前仓库实际布局以根目录 `AGENTS.md` 与 `README.md` 为准：
- 原 `compiler/stage1/` → 已转正为 `compiler/`；
- 原 `runtime/zeno/` → 已转正为 `runtime/`（导出 `runtime.<mod>.<name>` 106 符号）；
- 原 C++ Stage 0 (`compiler/` + `runtime/stage0/`) → 已封存至 `archive/stage0/`；
- 当前规格 + 示例总数为 **84 项**（74 `tests/spec` + 10 `examples`）。

## 修改冻结规范的强制同步清单（见 `DESIGN_AUDIT.md`）

改变任何语言或工具链规则时，同步检查并更新：
1. 对应的 `docs/*.md` 规范条目；
2. `compiler/`（及受影响的 `runtime/` / `lib/zeno/`）实现；
3. `tests/spec/` 正反用例与 `examples/` 对应示例；
4. 若影响公开接口或增量失效条件，同步核对 `Zeno.api` 与 `incremental-*` 用例。
