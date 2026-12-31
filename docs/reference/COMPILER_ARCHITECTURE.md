# Zeno 编译器架构

Zeno 编译器是一个用 Zeno 编写的原生程序。理解它要区分两件事：**前端、中端和后端决定源码如何成为可执行文件；构建驱动决定这一次有哪些步骤需要执行。** 冷构建和热构建共用同一套语义规则。本文说明当前主线实现；具体语言规则、命令行和磁盘格式分别以[语言规范](SPEC.md)、[CLI 契约](CLI_CONTRACT.md)、[编译与缓存](COMPILATION.md)和[编译包格式](COMPILED_PACKAGES.md)为准。

统一执行模型、常驻查询与常驻控制面整体重写（D0–D5，涵盖标准库能力下沉、MVCC 并发工作区、统一资源/RSS 治理与隔离执行 Worker 进程池）的设计与验收记录见[编译架构优化方案](COMPILER_ARCHITECTURE_PLAN.md)。

## 一次普通 Debug 构建

```mermaid
flowchart TD
    Input["源码、清单、锁文件、目标和工具链"] --> Daemon["纯 Zeno 常驻主控服务 zeno daemon serve（UDS/TCP 多路复用、MVCC 快照与 Single-Flight）"]
    Daemon --> Probe{"构建快照和输出是否有效？"}
    Probe -->|"有效"| Done["返回已有产物"]
    Probe -->|"输入未变，仅需修复输出"| Relink["尝试用已验证对象重新链接"]
    Probe -->|"需要编译"| Packages["准备依赖包接口与缓存 Debug 动态库 / 对象"]
    Relink -->|"无法恢复"| Packages
    Packages --> Front["根包前端：ItemTree / 摘要恢复，全量增量检查声明与函数体，形成 HIR"]
    Front --> Plan["计算可达项、规划代码生成单元、Debug 多态泛型去重 (polyGeneric)"]
    Plan -->|"脏单元"| Back["物化/复用 BodyMir → MIR/SSA → LLVM IR / ZMirWire → SHM 零拷贝隔离 zeno-llvm-worker (libLLVM-23)"]
    Plan -->|"干净单元"| Objects["复用已验证对象"]
    Back --> Link["极速链接器 (mold/wild/lld/ld) 按稳定序链接根包、上游 dylib 与运行时（Debug test 默认走并行隔离 MCJIT 免链接）"]
    Objects --> Link
    Packages -->|"上游 dylib / 对象就绪"| Link
```

快照命中发生在解析前。未命中只表示不能沿用整个结果，不意味着要全量重编：驱动还可以复用包接口、文件与模块摘要、函数检查结果和对象。反过来，改动后若有序链接输入不变，且已有输出也通过校验，仍可免链接。

## 三层中间表示分别解决什么问题

| 表示 | 已经知道什么 | 下一层如何使用 |
|---|---|---|
| AST / `ItemTree` | 源码写了哪些声明、表达式、模式和注解；`ItemTree` 抽取声明骨架并剥离函数体与源码偏移 | 名字解析与模块摘要优先消费 `ItemTree`；私有函数体修改不使声明骨架失效，未改模块直接恢复摘要。 |
| HIR（类型化的高层表示） | 引用对应哪个声明、表达式具有什么类型，以及所有权、借用、返回来源、效果与契约检查所得的事实 | 语义分析采用扁平栈与无堆热路径确定泛型实例和可达项。过滤测试按可达闭包懒检查，`check`/`build`/`--release` 全量增量检查。 |
| MIR / SSA MIR / `ZMirWire` | 显式控制流、赋值、调用、分支与清理边；支持按函数持久化 `BodyMir`（`ZBM1`）、原生块参数 SSA MIR（`ssaMir.zn`）与紧凑二进制 `ZMirWire`（`ZMW1`） | 中端验证控制流、静态化 DropFlag、执行 Debug 多态泛型去重（`polyGeneric.zn`）；后端按目标布局和 ABI 发射 LLVM IR 或直降二进制 `ZMirWire`。 |

Debug 始终自动启用 `-O0`、多态泛型代码共享、纯 Zeno 多路复用常驻服务 `zeno daemon serve`（零 `libLLVM` 链接，按需懒拉起受监管的隔离 `zeno-llvm-worker` 进行 `SharedMemory` 零拷贝 `libLLVM-23` 多线程编译，缺失或 Windows/ThinLTO 时自动回退 `clang`）、多包动态库拆分缓存（单文件自动静态）与并行单线程 fork 隔离 `JitWorkerPool` 测试执行。Release 预设为全平台（macOS / Linux / Windows）统一的 `-O3` + ThinLTO（Linux/Windows 自动选用 `lld`）、完整单态化用户泛型并严格链接 `libzeno-runtime.bc`。编译器拥有的 `CompileConfig` 支持 `-O0/-O1/-O2/-O3/-Os/-Oz` 与 `-flto=thin`/`-fno-lto` 独立覆盖，并纳入后端参数与缓存键。Zeno 的借用、效果、析构规则和布局在进入后端前已完全确定；`compiler/` 与 `zeno` CLI 本体保持零 `trust`、零 `libLLVM` 动态依赖，仅隔离执行子进程包 `apps/llvm-worker/` 通过 `trust extern "C"` 调用 `libLLVM` C API。

## 四种可复用的结果

| 边界 | 保存或验证的内容 | 可以省掉的工作 |
|---|---|---|
| 整次请求 | 输入内容、构建环境、输出及必要的链接计划 | 无改动的有效构建跳过前后端；输出缺失或改变时，可尝试只重新链接。 |
| 包 | 可见声明、布局、效果、泛型模板和对象清单。SDK 可按目标提供四个标准包，第三方也可发布 `.zpkg`。 | 接口可用即可启动下游前端，不必等待上游对象全部完成；已安装的匹配对象免重编。运行时接口与最终链接的运行时库各有职责。 |
| 文件、模块与函数 | 文件摘要描述源码结构，模块摘要记录声明与类型表面；函数和实例查询用稳定身份及实际读取的依赖判断有效性。 | 恢复干净声明与函数事实，只重查受影响部分。解码出的文件和模块摘要已归本次会话所有，载入分片时直接移动；绑定实际文件时仍会重映射源码位置，保证热缓存诊断位置正确。 |
| 代码生成单元 | 按稳定声明或实例身份分组，用单元输入与工具链身份确定对象键 | 只为脏单元物化、降级并运行 clang；干净对象按固定顺序参与链接。分组主要按规模决定，单元数与同时工作的线程数不是一回事。 |

例如，只改一个私有函数返回的字面量，输入快照会失效。若签名、布局、推导效果及调用者读取的其他事实未变，普通调用者的语义检查结果可以复用；若该函数可达，通常只需重编它所属的单元，再链接。若改成会产生新效果的调用，或改了跨包泛型模板，失效将沿对应依赖继续传播。能否复用取决于消费者读过什么，不只看函数是否标为私有。

## 调度、常驻服务与确定性

常规 CLI 请求与 `zeno lsp` 默认透明连接纯 Zeno 多路复用常驻主控服务 `zeno daemon serve`（[daemon.zn](../../compiler/engine/src/daemon.zn) + `daemon/{frame,protocol,capability,governor,workspace,execCtx,server}.zn`，零 `libLLVM` 依赖）：经 POSIX UDS（`0600`）/ Windows 环回 TCP（32B 随机令牌鉴权）10B 多路复用帧协议与 0ms 内核文件排他锁选主接入，在 `WorkspaceRegistry` 中为各工作区维护 Per-Workspace MVCC 不可变 `Shared<WorkspaceSnapshot>`、`FileSummaryCache` / 原地增量 `ModuleSummaryCache`、Single-Flight 计算去重、全局有界 L2 热查询分片池（[queryResident.zn](../../compiler/engine/src/driver/queryResident.zn)）、原生 `std.fs.FileWatcher` 零轮询监听与 `MemoryGovernor` 真实 OS RSS 三级水位治理（含 `AsyncSemaphore` 字节租约背压与 `std.os.releaseUnusedMemory`）；仅在需要代码生成/JIT 时经 [workerPool.zn](../../compiler/engine/src/backend/workerPool.zn) 懒拉起并监管隔离的 [zeno-llvm-worker](../../apps/llvm-worker/src/main.zn)（`SharedMemory` 零拷贝 8×2MiB 环直连 `libLLVM-23`、崩溃自愈与 RSS 轮换）和并行单线程 fork 隔离 `JitWorkerPool`（单次 `.o` 代码生成并持久化原生 test harness 以支持 `test-hit` 零重编复跑）；根包、上游包与检查入口统一经由 [packageAnalysis.zn](../../compiler/engine/src/driver/packageAnalysis.zn) 共享语义分析与单次安全回退，配合增量反锥效果求解（[effects.zn](../../compiler/engine/src/sema/effects.zn)）与优化后 MIR 结构校验（[verify.zn](../../compiler/engine/src/lowerMir/verify.zn)）。单文件与嵌套调用直连共享调度器（`scheduler.zn`）。

上游的“接口就绪”和“对象就绪”是两个时点；下游只在真正要链接时等待所需对象。根包后端按单元流式发射 LLVM IR，交给常驻后端 Worker 批量并行编译或有界队列中的 `clang` 工作者，发射和编译可以重叠。

调度可以因工作量或历史耗时改变，产物身份不能随之改变。例如，Debug 根包有至少 16 个单元、全部待编译且没有 0 号单元的有效历史耗时时，优先提交负责入口、静态数据和虚表的 0 号单元；多单元 Debug 多态泛型 thunk 严格按 CGU 局部归桶，不跨未降级的干净单元计数。这些规则不会改变成员分组、对象键、IR 清单或链接顺序。并行语义结果也按稳定顺序合并；[自举门禁](../../scripts/verify_bootstrap.sh)通过跨代比较运行时 IR 和编译器 IR 或多单元清单检验确定性。

根包多单元发射时，编译器按稳定的函数符号、实例和声明身份顺序处理待发射定义，额外声明也按固定顺序输出。这样同一份源码从查询缓存恢复时，即使 MIR 的物化顺序不同，函数定义及其首次引用的字符串仍按相同次序出现。[大工程回归](../../scripts/test_compiler_incremental_ir.py)在真实局部编辑后用空缓存重编，逐项比较完整 IR 清单。

## 同一框架如何服务不同命令

| 命令 | 停在哪里 |
|---|---|
| `check` / `api` | 取得语义结果和公开接口；前者默认启用快照复用并在适用时比对 `Zeno.api`，后者输出或按请求更新接口。均不链接程序。 |
| `build` | 按请求停在 LLVM IR、对象或最终二进制等产物；显式单单元输出与常规多单元可执行构建走不同后端路径。 |
| `test` | 选择示例并编译测试入口（harness），然后执行；Debug 宿主模式默认由常驻服务的并行 `JitWorkerPool` 在单线程 fork 隔离 MCJIT 子进程中免链接直接运行。测试快照命中可免重新编译，但仍要运行测试程序。 |
| `daemon` | 查询状态、停止、主动 GC、前台服务（`serve`）或以 `stdio` NDJSON 模式运行纯 Zeno 常驻编译控制面。 |
| `context` / `preview` | 只读复用解析和语义事实，分别查询上下文或检查候选编辑；请求执行受影响测试时在隔离位置运行，不发布候选到生产缓存。 |

**从代码读起：** [CLI 分派](../../apps/cli/src/main.zn) / [最小引擎入口](../../apps/zeno-core/src/main.zn) / [常驻服务](../../compiler/engine/src/daemon.zn)（`daemon/{frame,protocol,capability,governor,workspace,execCtx,server}.zn`）→ [会话与快照分支](../../compiler/engine/src/session/run.zn) → [上游包驱动](../../compiler/engine/src/driver/packageBuild.zn)（`driver/{packagePlan,packageCompile}.zn`）→ [声明骨架](../../compiler/engine/src/itemTree.zn)、[模块解析](../../compiler/engine/src/resolve.zn)与[语义检查](../../compiler/engine/src/sema.zn)（表达式/语句 `sema/expr*.zn`、摘要 `sema/summary*.zn`、契约 `sema/contract*.zn`）→ [查询复用](../../compiler/engine/src/driver/queryEngine.zn)（`driver/query{Types,Fingerprint,Probe,Summaries,Publish}.zn`）与[单元规划](../../compiler/engine/src/driver/unitPlan.zn) → [MIR 降级](../../compiler/engine/src/lowerMir.zn)、[BodyMir 缓存](../../compiler/engine/src/bodyMir.zn)、[SSA MIR](../../compiler/engine/src/ssaMir.zn)与[ZMirWire](../../compiler/engine/src/zmirWire.zn) → [Debug 多态泛型](../../compiler/engine/src/polyGeneric.zn)与[泛型共享](../../compiler/engine/src/llvm/genericShare.zn) → [LLVM 发射](../../compiler/engine/src/emitLlvm.zn)（布局与 ABI `backend/{layoutAbi,layoutCalc}.zn`）、[隔离 Worker 池](../../compiler/engine/src/backend/workerPool.zn)、[隔离 LLVM Worker](../../apps/llvm-worker/src/main.zn)、[并行对象编译](../../compiler/engine/src/backend/emitPipeline.zn)与[链接](../../compiler/engine/src/backend/link.zn)（`backend/{linkConfig,debugDylib,linkPlan}.zn`）。查询与调度贯穿多个阶段，这个阅读顺序不是固定执行顺序。
