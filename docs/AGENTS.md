# `docs/` AI 指南（语言规范、冻结设计与工程契约索引）

`docs/` 存放 Zeno v0.3 的语言规范、工程文档与系统设计。**遇到语义分歧或设计边界问题时，先按任务类型定位对应文档，避免凭猜测改代码。**

## 按任务类型快速查表

| 你正在处理什么任务？ | 首选文档 |
| --- | --- |
| 确认冻结设计边界、修改规则的同步条件 | [DESIGN_AUDIT.md](DESIGN_AUDIT.md) |
| 语法细节、优先级、换行、注解、文档注释 | [GRAMMAR.md](GRAMMAR.md) · [SPEC.md](SPEC.md) |
| 所有权、`move`/`mut`、`view struct`、借用返回 `from`、容器视图失效、`Interior<T>` | [SAFETY.md](SAFETY.md) |
| `@Pure`/`@NoAlloc`/`@NoPanic`/`@May`/`@Requires`/`@Ensures`、事实系统、`hole(name)`、`Zeno.api` | [CONTRACTS.md](CONTRACTS.md) |
| 形式化验证目标：规格语言、验证义务、模块组合、归纳证明与可信边界 | [FORMAL_VERIFICATION.md](FORMAL_VERIFICATION.md) |
| AI 友好度目标：语言与库设计、任务上下文、行为证据、补丁验收与独立评测 | [AI_UNDERSTANDING.md](AI_UNDERSTANDING.md) |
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
| 测试分类与性能验收目标 | [TESTING.md](TESTING.md) · [PERFORMANCE.md](PERFORMANCE.md) |

## 修改冻结规范的强制同步清单（见 `DESIGN_AUDIT.md`）

改变任何语言或工具链规则时，同步检查并更新：
1. 对应的 `docs/*.md` 规范条目；
2. `compiler/`（及受影响的 `lib/zeno/{runtime,...}/`）实现；
3. `tests/spec/` 正反用例、各包同级 `tests/` 黑盒测试与 `examples/` 对应示例；
4. 若影响公开接口或增量失效条件，同步核对 `Zeno.api` 与 `incremental-*` 用例。
