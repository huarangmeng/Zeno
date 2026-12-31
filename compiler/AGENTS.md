# `compiler/` 编译器库与 `apps/` 工具链应用

`compiler/` 收拢纯 Zeno 编译器生态的全部 `library` 包：`compiler/engine/`（包名 `compiler`，前端/中端/后端/缓存/常驻服务核心库）、`compiler/verify/`（深度验证与 SMT/BMC 编排）与 `compiler/verifyKernel/`（零 `trust` 最小证书内核）。独立可执行 `application` 入口统一位于 `apps/`：`apps/cli/`（用户 `zeno` CLI 与 `zeno daemon serve`）、`apps/llvm-worker/`（隔离 `libLLVM-23` 子进程）与 `apps/zeno-core/`（自举链最小 `build` 引擎入口）。依赖图严格禁止依赖 `kind = "application"` 的包。

## 分层设计

先读[编译器架构](../docs/reference/COMPILER_ARCHITECTURE.md)：它用一次构建串起下面各层，并说明快照命中、包接口就绪、函数复用和对象链接分别发生在哪里。

- **驱动与会话层**：用户命令行入口位于独立应用 `apps/cli`，最小自举引擎入口位于 `apps/zeno-core`；核心库 `compiler/engine/` 提供可复用的选项/会话/查询与纯 Zeno 多路复用常驻服务（`daemon.zn` 及 `daemon/{frame,protocol,capability,governor,workspace,execCtx,server}.zn`，由 `zeno daemon serve` 托管，零 `libLLVM` 链接，同时承载 CLI、`query` 与统一 `zeno lsp` 会话）。通过进程内统一构建调度器（`scheduler.zn`）与常驻全局调度/内存治理（`daemon/governor.zn`）协同包级流水线并行（`driver/{packagePlan,packageCompile,packageBuild,packagePublish,sdkPublish}.zn`）、分片查询引擎（`driver/{queryTypes,queryFingerprint,queryProbe,querySummaries,queryPublish,queryEngine}.zn`）、单文件 `ZPKC` v1 容器（`cache/zpkgContainer.zn`）与 `layout = 3` 工具链管理（`toolchain.zn`、`cli/toolchainCmd.zn`）、函数级并行语义检查、按工作量调度的流水线后端与编译会话，统一处理 `check`/`build`/`test`/`api`/`package`/`toolchain`/`daemon`/`lsp`/`preview`（`cli/{previewDiff,previewRunner,previewCmd}.zn` 与 `behavior/{model,diff}.zn` + `behavior.zn`）等入口、输入快照、产物发布与增量更新。
- **前端**：词法与语法分析构造扁平 AST 与 `ItemTree` 声明骨架（`itemTree.zn`，支持按需多模块并行懒解析）；模块与包解析建立依赖拓扑、可见性和符号表；语义分析采用扁平栈与只读冻结上下文 + 每函数轻量局部增量槽并行检查函数体（按 `DefId` 稳定序合并，过滤测试自动按可达闭包懒检查），其中表达式/语句降级按职责拆分为 `sema/{exprHelpers,exprValues,exprOps,exprClosure,exprCalls,exprControl,exprStmts,expr}.zn`，模块摘要编解码/捕获/恢复拆分为 `sema/{summaryCodec,summaryCapture,moduleSummarySema}.zn`，契约解析/状态/检查拆分为 `sema/{contractParse,contractState,contracts}.zn`，负责类型推导、所有权与借用、返回来源、效果与契约、泛型单态化，并产出 HIR。
- **中端与后端**：从 HIR 可达子集生成 MIR（支持位置无关 `BodyMir` 函数缓存 `bodyMir.zn`、原生块参数 SSA MIR `ssaMir.zn` 与紧凑二进制 `ZMirWire` `zmirWire.zn`），计算批量 `mayBeSet`/`mustBeSet` Drop 数据流并执行 MIR 优化（DropFlag 静态化与压缩、CFG 简化与 RPO 压缩、大型聚合就地构造与 NRVO）；Debug 模式默认启用多态泛型代码共享（`polyGeneric.zn` + `llvm/genericShare.zn`），`--release` 自动全单态化用户泛型。后端由 `backend/{layoutAbi,layoutCalc}.zn` 计算布局与 ABI 规则，规划稳定代码生成单元并按估算工作量优先调度，对标量与借用指针直接发射近 SSA LLVM IR；工具链配置、Debug 动态库拆分、链接计划与并发编译链接拆分为 `backend/{linkConfig,debugDylib,linkPlan,link}.zn`。常规请求经 UDS/Loopback TCP 10 字节多路复用帧透明路由至纯 Zeno 常驻服务 `zeno daemon serve`（按工作区 MVCC 不可变快照 + Single-Flight 去重 + 原生 `FileWatcher` + 三级优先级车道与真实 OS RSS 内存治理），按需懒拉起隔离的 `apps/llvm-worker/` 后端子进程池（`zeno-llvm-worker`：`backend/workerPool.zn` 托管的 `LlvmWorkerPool` 经 `SharedMemory` 零拷贝环形槽执行 `libLLVM-23` 多线程编译与崩溃自愈，及严格单线程 `JitWorkerPool` 并行执行 fork 隔离 MCJIT/ORC 测试，缺失或显式指定时自动回退并发 `clang`），支持 Debug 多包动态库拆分、极速链接器自动选择与全平台（macOS/Linux/Windows）统一的 Release `-O3` 并行 ThinLTO（严格链接 `libzeno-runtime.bc`）。运行时声明由运行时接口生成，而不是手工复制的清单。
- **支撑体系**：紧凑 32 位进程内索引与 `SpanTable`（`index.zn`）、确定性 UTF-8 字符串驻留与类型键（`intern.zn`）、分阶段 `CompilationArena` 与可复用数据流/SSA/代码生成缓冲（`arena.zn`）、诊断排序与 JSON/文本输出、稳定标识与接口摘要、包产物/查询/依赖/快照缓存、代码生成单元规划、编译遥测，以及 `zeno test` 的测试发现、harness 生成、缓存复用与报告输出。

## 设计原则

- 阶段之间只通过明确的中间表示协作（AST、HIR、MIR），避免跨层直接依赖内部数据结构。
- 前端与中端大量使用 Arena 索引结构，新增节点或扩容时不能跨修改操作保留旧引用。
- 编译器必须确定性地产生 IR、符号名、诊断和缓存键；任何依赖哈希遍历、时间或绝对路径的行为都会破坏自举不动点。
- 包接口、效果摘要与稳定标识决定增量失效范围；缓存命中必须等价于重新编译的结果。
- 编译器认知的内建类型、预导入、集合布局和运行时接口，必须与 `lib/zeno/` 的声明及实现保持一致。
- 编译器自身的单元测试以内嵌 `example` 为主；语言与工具链行为由根目录规格测试验收。

具体规范见 [语言规范](../docs/reference/SPEC.md)、[安全规则](../docs/reference/SAFETY.md)、[契约与效果](../docs/reference/CONTRACTS.md)、[编译与缓存](../docs/reference/COMPILATION.md) 和 [CLI 契约](../docs/reference/CLI_CONTRACT.md)；验证方式见 [scripts/AGENTS.md](../scripts/AGENTS.md)。
