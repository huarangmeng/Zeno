# `compiler/` 编译器

`compiler/` 是纯 Zeno 实现的编译器包。它把 Zeno 源码与包清单转换为原生程序：前端建立语言语义与所有权/效果模型，中端整理为带析构信息的控制流图，后端输出确定性的文本 LLVM IR 并调用外部工具链完成编译与链接。编译器本身不使用 `trust` 或 C 互操作，保持完全自举。

## 分层设计

先读[编译器架构](../docs/reference/COMPILER_ARCHITECTURE.md)：它用一次构建串起下面各层，并说明快照命中、包接口就绪、函数复用和对象链接分别发生在哪里。

- **驱动与会话层**：用户命令行入口位于独立 Zeno 应用 `packages/cli`；编译器包提供可复用的选项/会话/查询能力与仅支持内部 `build` 的最小引擎入口。通过进程内统一构建调度器（`scheduler.zn`）协同包级流水线并行（`InterfaceReady` / `ObjectReady`）、函数级并行语义检查、按工作量调度的流水线后端与编译会话，统一处理 `check`/`build`/`test`/`api` 等入口、输入快照、产物发布与增量更新。
- **前端**：词法与语法分析构造扁平 AST（支持按需多模块并行懒解析）；模块与包解析建立依赖拓扑、可见性和符号表；语义分析通过只读冻结上下文与每函数轻量局部增量槽并行检查函数体（按 `DefId` 稳定序合并），负责类型推导、所有权与借用、返回来源、效果与契约、泛型单态化，并产出 HIR。
- **中端与后端**：从 HIR 可达子集生成 MIR，计算批量 `mayBeSet`/`mustBeSet` Drop 数据流并执行 MIR 优化（DropFlag 静态化与压缩、CFG 简化与 RPO 压缩、大型聚合就地构造与 NRVO）；后端根据布局与 ABI 规则规划稳定代码生成单元并按估算工作量优先调度，对标量与借用指针直接发射近 SSA LLVM IR（大聚合 copy/zero 走 `llvm.memcpy`/`llvm.memset`），经有界生产者-消费者队列将 IR 发射与 `clang` 并发编译重叠执行（Dev `-O0` 链接 `libzeno-runtime.a`；Release `-O3` 在 macOS/Linux 启用并行 ThinLTO 并优先链接 `libzeno-runtime.bc`）、缓存对象并按稳定序链接。运行时声明由运行时接口生成，而不是手工复制的清单。
- **支撑体系**：紧凑 32 位进程内索引与 `SpanTable`（`index.zn`）、确定性 UTF-8 字符串驻留与类型键（`intern.zn`）、分阶段 `CompilationArena` 与可复用数据流/SSA/代码生成缓冲（`arena.zn`）、诊断排序与 JSON/文本输出、稳定标识与接口摘要、包产物/查询/依赖/快照缓存、代码生成单元规划、编译遥测，以及 `zeno test` 的测试发现、harness 生成、缓存复用与报告输出。

## 设计原则

- 阶段之间只通过明确的中间表示协作（AST、HIR、MIR），避免跨层直接依赖内部数据结构。
- 前端与中端大量使用 Arena 索引结构，新增节点或扩容时不能跨修改操作保留旧引用。
- 编译器必须确定性地产生 IR、符号名、诊断和缓存键；任何依赖哈希遍历、时间或绝对路径的行为都会破坏自举不动点。
- 包接口、效果摘要与稳定标识决定增量失效范围；缓存命中必须等价于重新编译的结果。
- 编译器认知的内建类型、预导入、集合布局和运行时接口，必须与 `lib/zeno/` 的声明及实现保持一致。
- 编译器自身的单元测试以内嵌 `example` 为主；语言与工具链行为由根目录规格测试验收。

具体规范见 [语言规范](../docs/reference/SPEC.md)、[安全规则](../docs/reference/SAFETY.md)、[契约与效果](../docs/reference/CONTRACTS.md)、[编译与缓存](../docs/reference/COMPILATION.md) 和 [CLI 契约](../docs/reference/CLI_CONTRACT.md)；验证方式见 [scripts/AGENTS.md](../scripts/AGENTS.md)。
