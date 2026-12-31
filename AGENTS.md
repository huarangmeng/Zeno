# Zeno 仓库指南

Zeno 是一门面向原生程序的系统语言，编译器与宿主运行时均由 Zeno 自身实现。本仓库是自举的语言实现、内建库与验收体系：整体设计见 `docs/`，精确语义和工具链契约以 `docs/reference/` 中的规范为准，本文件只给出顶层结构和工程边界。

## 顶层结构

| 目录 | 负责什么 | 详细指南 |
| --- | --- | --- |
| `compiler/` | 自举编译器库层：`engine/`（`compiler` 核心库）、`verify/`（深度验证库）与 `verifyKernel/`（最小证书内核） | [compiler/AGENTS.md](compiler/AGENTS.md) |
| `apps/` | 独立可执行应用：`cli/`（统一 `zeno` CLI 与 `zeno daemon serve`）、`llvm-worker/`（隔离 `libLLVM-23` 后端）与 `zeno-core/`（最小引擎入口） | [compiler/AGENTS.md](compiler/AGENTS.md) |
| `lib/zeno/` | 内建标准库与纯 Zeno 宿主运行时，按 `core` / `runtime` / `alloc` / `std` 分层 | [lib/zeno/AGENTS.md](lib/zeno/AGENTS.md) |
| `tests/` | 语言与工具链规格测试、各包级测试及运行时 C ABI 边界验证 | [tests/AGENTS.md](tests/AGENTS.md) |
| `scripts/` | 自举门禁、日常验证与验收驱动脚本 | [scripts/AGENTS.md](scripts/AGENTS.md) |
| `examples/` | 可执行的语言特性示例，同时作为端到端验收样例 | [examples/AGENTS.md](examples/AGENTS.md) |
| `docs/` | 子系统的整体设计、职责边界与取舍 | [设计索引](docs/README.md) |
| `docs/reference/` | 精确语义、工程契约与操作手册 | [参考索引](docs/reference/README.md) |

## 整体架构

- 编译流水线把源码与包清单逐步降级为 AST、HIR、MIR，再生成确定性的文本 LLVM IR，经 `clang` 与运行时静态库产出原生程序。
- 标准库采用能力分层：`core` 提供无堆、无宿主的基础抽象；`runtime` 以纯 Zeno 实现宿主能力并导出稳定 C ABI；`alloc` 在其上提供显式分配器的拥有型容器；`std` 面向宿主程序提供 IO、文件系统、并发与任务接口。
- 编译器与标准库共同定义语言内建类型和运行时边界，二者通过公开接口、布局约定和声明生成保持同步。

## 工程原则

- **规范先于实现**：修改语法、类型、所有权、契约、清单或工具链行为前，先确认 `docs/reference/` 中对应规范，再同步更新实现、测试与示例。
- **接口即契约**：标准库签名与效果、编译器降级与布局、运行时导出符号及 C ABI 头文件必须一起核对，不能只改其中一侧。
- **确定性优先**：编译器输出、诊断顺序、公开接口摘要与离线缓存必须可复现，才能通过双不动点自举和跨代对比。
- **测试贴近职责**：包行为测试放在各包同级 `tests/`，语言与工具链契约测试放在 `tests/spec/`，宿主 ABI 验证保留在独立测试中。
- **禁止默认提交报告**：除非用户明确要求将某份报告纳入版本控制，否则禁止提交实验、性能测量、基准运行或验收报告，以及随附的原始样本、日志和证据压缩包。此规则适用于任何目录和文件格式。要求运行测试、生成报告或推送代码，不等于要求提交报告；本地产物放入 `out/` 或 `build/`。可复用的测试、测量脚本和验收方法仍按正常工程规范维护。
- **隔离构建产物**：临时产物只写入 `out/` 或 `build/`，不要污染源码目录。

标准库日常修改优先补所属包的单元测试，用 `zeno test <pkg> --filter tests.<模块>.` 验证受影响行为；跨包契约和运行时 ABI 变化按[测试范围](docs/reference/TESTING.md#标准库日常改动按行为选测)扩大验证。编译器日常验证使用 `scripts/dev_verify.sh`，完整自举门禁是 `scripts/verify_bootstrap.sh`；命令行见 [CLI 契约](docs/reference/CLI_CONTRACT.md)。
