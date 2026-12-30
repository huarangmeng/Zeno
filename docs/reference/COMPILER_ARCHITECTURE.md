# Zeno 编译器架构

Zeno 编译器是一个用 Zeno 编写的原生程序。理解它要区分两件事：**前端、中端和后端决定源码如何成为可执行文件；构建驱动决定这一次有哪些步骤需要执行。** 冷构建和热构建共用同一套语义规则。本文说明当前主线实现；具体语言规则、命令行和磁盘格式分别以[语言规范](SPEC.md)、[CLI 契约](CLI_CONTRACT.md)、[编译与缓存](COMPILATION.md)和[编译包格式](COMPILED_PACKAGES.md)为准。

统一执行模型、常驻查询与常驻控制面整体重写（D0–D5，涵盖标准库能力下沉、MVCC 并发工作区、统一资源/RSS 治理与隔离执行 Worker 进程池）的目标设计见[编译架构优化方案](COMPILER_ARCHITECTURE_PLAN.md)。

## 一次普通 Debug 构建

```mermaid
flowchart TD
    Input["源码、清单、锁文件、目标和工具链"] --> Daemon["统一常驻服务 zeno-daemon（单实例多工作区 LRU 缓存池与代次）"]
    Daemon --> Probe{"构建快照和输出是否有效？"}
    Probe -->|"有效"| Done["返回已有产物"]
    Probe -->|"输入未变，仅需修复输出"| Relink["尝试用已验证对象重新链接"]
    Probe -->|"需要编译"| Packages["准备依赖包接口与缓存 Debug 动态库 / 对象"]
    Relink -->|"无法恢复"| Packages
    Packages --> Front["根包前端：ItemTree / 摘要恢复，全量增量检查声明与函数体，形成 HIR"]
    Front --> Plan["计算可达项、规划代码生成单元、Debug 多态泛型去重 (polyGeneric)"]
    Plan -->|"脏单元"| Back["物化/复用 BodyMir → MIR/SSA → LLVM IR / ZMirWire → 进程内 libLLVM (zeno-daemon)"]
    Plan -->|"干净单元"| Objects["复用已验证对象"]
    Back --> Link["极速链接器 (mold/wild/lld/ld) 按稳定序链接根包、上游 dylib 与运行时（Debug test 默认走 MCJIT 免链接）"]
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

Debug 始终自动启用 `-O0`、多态泛型代码共享、统一纯 Zeno 常驻服务 `zeno-daemon`（单实例多工作区 LRU 前端缓存 + 进程内 `libLLVM-23` 多线程编译，缺失或 Windows/ThinLTO 时自动回退 `clang`）、多包动态库拆分缓存（单文件自动静态）与独占 fork 隔离 MCJIT 测试执行。Release 预设为全平台（macOS / Linux / Windows）统一的 `-O3` + ThinLTO（Linux/Windows 自动选用 `lld`）、完整单态化用户泛型并严格链接 `libzeno-runtime.bc`。编译器拥有的 `CompileConfig` 支持 `-O0/-O1/-O2/-O3/-Os/-Oz` 与 `-flto=thin`/`-fno-lto` 独立覆盖，并纳入后端参数与缓存键。Zeno 的借用、效果、析构规则和布局在进入后端前已完全确定；`compiler/` 与 `zeno` CLI 本体保持零 `trust`，仅独立常驻包 `packages/daemon/` 通过 `trust extern "C"` 调用 `libLLVM` C API。

## 四种可复用的结果

| 边界 | 保存或验证的内容 | 可以省掉的工作 |
|---|---|---|
| 整次请求 | 输入内容、构建环境、输出及必要的链接计划 | 无改动的有效构建跳过前后端；输出缺失或改变时，可尝试只重新链接。 |
| 包 | 可见声明、布局、效果、泛型模板和对象清单。SDK 可按目标提供四个标准包，第三方也可发布 `.zpkg`。 | 接口可用即可启动下游前端，不必等待上游对象全部完成；已安装的匹配对象免重编。运行时接口与最终链接的运行时库各有职责。 |
| 文件、模块与函数 | 文件摘要描述源码结构，模块摘要记录声明与类型表面；函数和实例查询用稳定身份及实际读取的依赖判断有效性。 | 恢复干净声明与函数事实，只重查受影响部分。解码出的文件和模块摘要已归本次会话所有，载入分片时直接移动；绑定实际文件时仍会重映射源码位置，保证热缓存诊断位置正确。 |
| 代码生成单元 | 按稳定声明或实例身份分组，用单元输入与工具链身份确定对象键 | 只为脏单元物化、降级并运行 clang；干净对象按固定顺序参与链接。分组主要按规模决定，单元数与同时工作的线程数不是一回事。 |

例如，只改一个私有函数返回的字面量，输入快照会失效。若签名、布局、推导效果及调用者读取的其他事实未变，普通调用者的语义检查结果可以复用；若该函数可达，通常只需重编它所属的单元，再链接。若改成会产生新效果的调用，或改了跨包泛型模板，失效将沿对应依赖继续传播。能否复用取决于消费者读过什么，不只看函数是否标为私有。

## 调度、常驻服务与确定性

常规 CLI 请求默认透明连接统一常驻服务 `zeno-daemon`（[daemon.zn](../../compiler/src/daemon.zn) + [packages/daemon](../../packages/daemon/src/main.zn)），在单实例多工作区 LRU 缓存池（默认上限 6 个热工作区、1024 MiB 内存预算）中维护 `FileSummaryCache` / 原地增量 `ModuleSummaryCache` / 有界 L2 热查询分片池（[queryResident.zn](../../compiler/src/driver/queryResident.zn)）、后台自适应文件监听与单调 `revision`，并通过纯 Zeno `Condvar` 进程内通道（[inprocBridge.zn](../../compiler/src/backend/inprocBridge.zn)）零二次 IPC 直调 `libLLVM-23` 流式编译 CGU，同时按需托管 fork 隔离 ORC/MCJIT 子进程（单次 `.o` 代码生成并持久化原生 test harness 以支持 `test-hit` 零重编复跑）；根包、上游包与检查入口统一经由 [packageAnalysis.zn](../../compiler/src/driver/packageAnalysis.zn) 共享语义分析与单次安全回退，配合增量反锥效果求解（[effects.zn](../../compiler/src/sema/effects.zn)）与优化后 MIR 结构校验（[verify.zn](../../compiler/src/lowerMir/verify.zn)）。CI 与单文件请求走进程内统一调度器（`scheduler.zn`）直连路径。

上游的“接口就绪”和“对象就绪”是两个时点；下游只在真正要链接时等待所需对象。根包后端按单元流式发射 LLVM IR，交给常驻后端 Worker 批量并行编译或有界队列中的 `clang` 工作者，发射和编译可以重叠。

调度可以因工作量或历史耗时改变，产物身份不能随之改变。例如，Debug 根包有至少 16 个单元、全部待编译且没有 0 号单元的有效历史耗时时，优先提交负责入口、静态数据和虚表的 0 号单元；多单元 Debug 多态泛型 thunk 严格按 CGU 局部归桶，不跨未降级的干净单元计数。这些规则不会改变成员分组、对象键、IR 清单或链接顺序。并行语义结果也按稳定顺序合并；[自举门禁](../../scripts/verify_bootstrap.sh)通过跨代比较运行时 IR 和编译器 IR 或多单元清单检验确定性。

根包多单元发射时，编译器按稳定的函数符号、实例和声明身份顺序处理待发射定义，额外声明也按固定顺序输出。这样同一份源码从查询缓存恢复时，即使 MIR 的物化顺序不同，函数定义及其首次引用的字符串仍按相同次序出现。[大工程回归](../../scripts/test_compiler_incremental_ir.py)在真实局部编辑后用空缓存重编，逐项比较完整 IR 清单。

## 同一框架如何服务不同命令

| 命令 | 停在哪里 |
|---|---|
| `check` / `api` | 取得语义结果和公开接口；前者默认启用快照复用并在适用时比对 `Zeno.api`，后者输出或按请求更新接口。均不链接程序。 |
| `build` | 按请求停在 LLVM IR、对象或最终二进制等产物；显式单单元输出与常规多单元可执行构建走不同后端路径。 |
| `test` | 选择示例并编译测试入口（harness），然后执行；Debug 宿主模式默认由 `zeno-daemon` 在 fork 隔离的 MCJIT 子进程中免链接直接运行。测试快照命中可免重新编译，但仍要运行测试程序。 |
| `daemon` | 启动、查询状态、停止或以 stdio NDJSON 模式运行统一常驻编译服务 `zeno-daemon`。 |
| `context` / `preview` | 只读复用解析和语义事实，分别查询上下文或检查候选编辑；请求执行受影响测试时在隔离位置运行，不发布候选到生产缓存。 |

**从代码读起：** [CLI 分派](../../compiler/src/main.zn) / [常驻服务](../../compiler/src/daemon.zn)（`daemon/{protocol,cachePool,server}.zn`）→ [会话与快照分支](../../compiler/src/session/run.zn) → [上游包驱动](../../compiler/src/driver/packageBuild.zn)（`driver/{packagePlan,packageCompile}.zn`）→ [声明骨架](../../compiler/src/itemTree.zn)、[模块解析](../../compiler/src/resolve.zn)与[语义检查](../../compiler/src/sema.zn)（表达式/语句 `sema/expr*.zn`、摘要 `sema/summary*.zn`、契约 `sema/contract*.zn`）→ [查询复用](../../compiler/src/driver/queryEngine.zn)（`driver/query{Types,Fingerprint,Probe,Summaries,Publish}.zn`）与[单元规划](../../compiler/src/driver/unitPlan.zn) → [MIR 降级](../../compiler/src/lowerMir.zn)、[BodyMir 缓存](../../compiler/src/bodyMir.zn)、[SSA MIR](../../compiler/src/ssaMir.zn)与[ZMirWire](../../compiler/src/zmirWire.zn) → [Debug 多态泛型](../../compiler/src/polyGeneric.zn)与[泛型共享](../../compiler/src/llvm/genericShare.zn) → [LLVM 发射](../../compiler/src/emitLlvm.zn)（布局与 ABI `backend/{layoutAbi,layoutCalc}.zn`）、[进程内后端桥](../../compiler/src/backend/inprocBridge.zn)、[后端客户端](../../compiler/src/backend/workerClient.zn)、[统一纯 Zeno Daemon](../../packages/daemon/src/main.zn)、[并行对象编译](../../compiler/src/backend/emitPipeline.zn)与[链接](../../compiler/src/backend/link.zn)（`backend/{linkConfig,debugDylib,linkPlan}.zn`）。查询与调度贯穿多个阶段，这个阅读顺序不是固定执行顺序。
