# 下一代编译器架构升级与提速方案

本文是目标设计。当前主线实现见[编译器架构](COMPILER_ARCHITECTURE.md)与[编译与缓存](COMPILATION.md)，验收口径见[性能手册](PERFORMANCE.md)。

上一阶段的局部提速项（大聚合指针读写、探测与源码加载去重及并行读、冷查询按需解码、隔离编辑器会话 [editorSession.zn](../../compiler/src/cli/editorSession.zn)、共享只读表发射）已合入主线。现有“阶段式全包推模型 + 外挂磁盘缓存 + 文本 LLVM IR + 外部 `clang` 子进程 + 全量冷链接”范式已逼近性能与复杂度天花板。本文给出**不自研机器码后端**前提下的下一代全链路架构重构方案，目标是将冷构建、热增量构建、语义检查、测试运行与 Release 构建同步推向理论上限。

## 设计红线与目标上限

### 四条不可突破的工程红线

1. **不自研机器码后端**：不从零实现 ISA 指令选择、寄存器分配与机器码编码。Dev 代码生成挂载成熟极速后端 **Cranelift**，Release 优化与代码生成继续由 **LLVM（`libLLVM`）** 承担。
2. **保持编译器本体纯 Zeno、无 `trust`、完全自举**：遵守 [compiler/AGENTS.md](../../compiler/AGENTS.md) 约束。Cranelift、`libLLVM` 与内存 JIT 通过极薄的外置常驻后端进程（`zeno-backend-worker`）以二进制 IPC 协作，`compiler/` 本体不引入任何 C/Rust FFI 或 `trust`。
3. **跨后端与冷/热语义完全等价**：Dev（Cranelift + 多态泛型 + 动态库/JIT）、Release（LLVM `-O3` ThinLTO + 单态化）、常驻服务（`zenod`）与无守护冷构建（`--no-daemon`）必须遵守同一套语言语义、内存布局（[layoutAbi.zn](../../compiler/src/backend/layoutAbi.zn)）、借用/来源/效果、清理次序与错误行为。
4. **自举确定性不放松**：[verify_bootstrap.sh](../../scripts/verify_bootstrap.sh) 继续以 `--no-daemon` 校验跨代双不动点，常驻模式必须与冷构建产出等价产物与一致诊断。

### 目标性能预算（现代 16 核开发机，标准库 SDK 预编）

| 场景 | 当前架构瓶颈 | 10 万行工程目标（p95） | 100 万行多包工程目标（p95） | 核心贡献支柱 |
| --- | --- | --- | --- | --- |
| 热单函数 `check` / `context` / `preview` | 进程启停、目录扫描、磁盘索引解码 | **< 10 ms** | **3 ~ 15 ms**（与总规模近似无关） | 支柱 1 + 支柱 3 |
| 热单函数 Dev `build`（含链接） | 脏 CGU 重物化、`clang -O0`、全量冷链接 | **< 60 ms**（含预热 < 25 ms） | **50 ~ 120 ms**（工作区按包动态库）；单巨型根包 **250 ~ 700 ms** | 支柱 1 + 支柱 3 + 支柱 4 + 支柱 5 |
| 热编辑后运行 `zeno test`（受影响用例） | 重编 harness、系统链接、macOS codesign | **< 40 ms** | **20 ~ 50 ms**（JIT 跳过大二进制链接与签名） | 支柱 3 + 支柱 4（JIT） |
| 冷 Dev `build`（全量 Eager） | 全单态化膨胀、写 `.ll`、`clang -O0`、全量链接 | **< 0.6 s** | **2.5 ~ 4.5 s**（Cranelift 单遍）；Linux 可选 TPDE **1.8 ~ 3.2 s** | 支柱 1 + 支柱 2 + 支柱 4 + 支柱 5 |
| 冷启动 `zeno test --filter` / `--lazy` | 全量检查不可达代码与全量编译 | **< 0.25 s** | **0.5 ~ 1.2 s**（按 10%~20% 可达闭包测算） | 支柱 1（可达优先）+ 支柱 4（JIT） |
| 无修改重复 `build` / `test` | 冷进程启动与快照探测 | **< 15 ms**（0 后端、0 链接） | **5 ~ 15 ms**（`zenod` 代次直返） | 支柱 3 |
| Release `-O3` ThinLTO 构建 | 文本 `.ll` 膨胀与多进程 `clang` 冷启 | **提速 2x ~ 3x** | **提速 2x ~ 3x** | 支柱 2 + 支柱 4（常驻 `libLLVM`） |

> **说明**：100 万行工程的冷构建预算基于约 40 MB 源码、3,000~5,000 个文件、3 万~5 万个函数，在 16 核现代开发机（NVMe SSD）上前端、MIR 降级与后端代码生成流式重叠执行测算。若 100 万行全部堆积在单一巨型包内不做包级动态库拆分，热 `build` 下限将受制于单次重链几十 MB 目标二进制的系统链接耗时。

## 目标架构全景

```mermaid
flowchart LR
    CLI["薄 CLI / IDE / AI 客户端"] -->|"Unix Socket / Pipe IPC"| Daemon["zenod 常驻编译服务"]
    FS["OS 文件监听 (FSEvents/inotify)"] -->|"脏文件事件"| Daemon

    subgraph Daemon["zenod（100% 纯 Zeno，无 trust，按工作区自动启停）"]
        Q["原生 Demand-Driven Query DAG (内存态 + Early Cutoff)"]
        IT["ItemTree (声明骨架，函数体改动零失效)"]
        IR["Per-Function 不可变 BodyHir / SSA BodyMir"]
        Poly["Dev 多态泛型降级 (单份代码 + TypeDesc)"]
        Q --> IT --> IR --> Poly
    end

    Daemon -->|"共享内存 / 管道传紧凑二进制 ZMirWire / BC（零 .ll 写盘、零 fork）"| Worker["zeno-backend-worker 常驻后端进程"]

    subgraph Worker["zeno-backend-worker（薄外置进程，常驻 ISA / TargetMachine）"]
        DevBE["Dev 引擎: Cranelift 单遍快速模式 (Linux 可选插槽: TPDE)"]
        JIT["zeno test / run: Cranelift JIT 内存执行 (零链接、零签名)"]
        RelBE["Release 引擎: libLLVM 进程内 -O3 ThinLTO"]
    end

    DevBE -->|"变更包细粒度脏 .o + 工作区/上游 .dylib/.so"| Link["极速链接器 (lld / wild / mold)"]
    RelBE --> Link
```

## 五大核心支柱实施方案

### 支柱 1：原生 Demand-Driven Query、`ItemTree` 与 Per-Function 不可变 IR

当前核心编译器是全局扁平 Arena + 阶段式推模型，不得不由 [queryEngine.zn](../../compiler/src/driver/queryEngine.zn)（5,600+ 行）、[moduleSummarySema.zn](../../compiler/src/sema/moduleSummarySema.zn)（3,200+ 行）和 [unitPlan.zn](../../compiler/src/driver/unitPlan.zn)（1,900+ 行）在外围维护一套双轨缓存与重放系统；并行检查需冻结再重映射（[parallelCheck.zn](../../compiler/src/sema/parallelCheck.zn)），脏 CGU 内的干净函数被迫走 `materializeDirtyDevUnits` 重算。

1. **引入声明骨架层 `ItemTree`**：在 [parse.zn](../../compiler/src/parse.zn) 与 [resolve.zn](../../compiler/src/resolve.zn) 之间增加轻量 `ItemTree`，仅提取模块、导入、声明头、字段/变体、签名、泛型参数、impl 头与注解，剥离函数体与绝对源码偏移。名字解析、可见性与模块摘要只消费 `ItemTree`。修改任意函数体时 `ItemTree` 摘要不变，名字解析与声明表构建直接早停（0 开销）。
2. **拆分全局大数组为 Per-Function 不可变 `BodyHir` / `BodyMir`**：重构 [hir.zn](../../compiler/src/hir.zn) 与 [mir.zn](../../compiler/src/mir.zn)，将函数体的表达式、模式、局部变量、基本块、侧表与字符串池下沉为按稳定 `DefId` 索引的独立不可变对象；局部句柄从 0 编号，跨函数仅通过稳定 `DefId` / `TypeKey` 引用。
   - 并行语义检查不再冻结与重映射全局 Arena，每个函数天然无锁独立产出不可变 `BodyHir`。
   - 干净函数的 `BodyMir` 直接按 `DefId` 常驻内存或按块持久化，彻底消除 `materializeDirtyDevUnits` 对干净函数的重解析与重检查。
3. **统一拉取式 Query DAG 与自动 Early Cutoff**：以统一查询引擎取代外挂双轨缓存，建立核心查询链：
   `fileText(File)` → `itemTree(File)` → `moduleDefMap(Mod)` → `fnSignature(DefId)` / `typeLayout(DefId)` → `checkBody(DefId)` → `fnEffects(DefId)` → `lowerSsaMir(DefId)` → `codegenItem(Key)`。
   每次求值自动记录实际读边，输出指纹不变即切断下游失效传播；逐步淘汰旧 `queryEngine.zn` 的手工重放逻辑与 `unitPlan.zn` 中的规范类型字符串逆解析器。
4. **前端热路径零堆分配重构与编译器自举 PGO**：
   - 重构 [sema/state.zn](../../compiler/src/sema/state.zn) 中的 `FnMeta`、`LocalBinding`、`BodyContext`、`FactRef` 与借用来源记录，将高频 `String` / `Vec<String>` 替换为驻留 32 位整型句柄（`InternStrId` / `HirLocalId`）与紧凑 BitSet；每个工作线程持有可复用 `SemaBodyScratch` 临时区，检查完单个函数立即 `reset()` 复用内存，消除函数级小块堆分配风暴。
   - 在官方 SDK 发布构建流水线中为 `zeno` 编译器本体开启 **LLVM PGO（Profile-Guided Optimization）**（以自举编译工作负载采集热点分支分布），额外释放 20%~35% 的纯前端与查询引擎吞吐。
5. **可达优先惰性检查（Reachable-First / `--lazy`）**：
   - `zeno check` 与 `zeno build --release` 始终坚持全包完整语义检查，不放宽任何语言规则。
   - 针对 `zeno test --filter <pattern>` 与快速 Dev 迭代（`zeno build --lazy`），沿入口/选中用例的可达调用图优先拉取并检查可达函数闭包，立即可达降级并执行；工作区内其余不可达函数在 `zenod` 空闲线程后台异步补查并上报诊断，既获得 Zig 式的冷启动秒跑体验，又不丢失完整静态检查。

**验收**　修改单个私有函数体时：`ItemTree` 命中、名字解析与声明重建数为 0、同单元干净函数物化数为 0；多线程并行检查取消全局重映射，与单线程产出位级一致的查询结果和 IR；前端单核吞吐（含 `checkBody` + `lowerSsaMir`）较当前基线提升 >= 3x；`zeno test --filter` 仅按可达闭包触发前端检查。

---

### 支柱 2：原生 SSA MIR、语言事实前置优化与二进制 `ZMirWire` 契约

当前 [lowerMir.zn](../../compiler/src/lowerMir.zn) 输出带临时槽的 CFG MIR，标量 SSA 推迟到 [llvm/ssa.zn](../../compiler/src/llvm/ssa.zn) 的文本发射期拼装，难以被多后端共享，且高层语义事实在进入后端前未能充分变现为指令瘦身。

1. **升级 MIR 为原生块参数 SSA（Block-Parameter SSA）**：将 `llvm/ssa.zn` 能力上提至 MIR 层，标量与借用指针直接表示为 SSA 值与基本块参数（天然一对一映射 Cranelift CLIF，且无损转换为 LLVM `phi`）；大聚合与取地址变量保留显式内存槽、`memcpy`/`memmove`/`memset`、就地构造与 NRVO 语义。
2. **中端可证明事实优化 Pass**：在 [lowerMir/verify.zn](../../compiler/src/lowerMir/verify.zn) 校验后，严格依据[IR 规范](IR.md)与[契约与效果](CONTRACTS.md)提供的独立证据（绝不凭未经证明的前置条件或 `trust` 假设）：
   - 保留并增强 DropFlag 静态化、CFG 简化与不可达清理边消除；
   - 基于分支事实（`SlotFact`、范围事实、`startsWith`/长度检查）前置消除冗余边界与溢出检查、裁剪已知 `Option`/`Result` 分支；
   - 实现非逃逸带捕获闭包的栈环境分配降级，消除高频回调场景的堆分配与间接开销。
3. **定义二进制函数级后端线协议 `ZMirWire`**：设计定长头部 + 紧凑二进制负载的 `ZMirWire` 协议，携带目标三元组、编译模式、布局与 ABI 分类表（直接复用 [layoutAbi.zn](../../compiler/src/backend/layoutAbi.zn)）、`TypeDesc` 表、SSA MIR 函数体与外部符号声明。`ZMirWire` 既是 `zenod` 发送给 `zeno-backend-worker` 的唯一输入契约，也可按需直接摘要校验，彻底取代开发路径上的文本 `.ll` 拼接。

**验收**　MIR 验证器全量覆盖新 SSA 形态；同一份 `ZMirWire` 经 Cranelift 与 LLVM 后端分别编译后通过全量语言与 ABI 测试；Release 路径输入 LLVM 的 IR 指令数相对现状下降 >= 30%。

---

### 支柱 3：常驻编译服务 `zenod` 与 OS 文件监听

现有 [editorSession.zn](../../compiler/src/cli/editorSession.zn) 仅服务于受限编辑器检查；常规 `zeno build`、`zeno test`、`zeno check` 每次均冷启进程并反复反序列化磁盘索引，成为热编译不可压缩的固定底噪。

1. **按工作区隔离的常驻守护进程 `zenod`**：
   - 将 CLI 改为轻量客户端：按 `(workspaceRoot, compilerDigest, sdkDigest, target)` 计算工作区端点，经本机 Unix Domain Socket（Windows 为 Named Pipe）连接或按需自动拉起 `zenod`。
   - 所有命令（`check`、`build`、`test`、`api`、`context`、`preview`）与未来 LSP 客户端统一路由至同一个 `zenod` 内存 Query 图。
   - 支持空闲超时自动退出（如默认 15 分钟）与内存水位上限（LRU 淘汰冷 AST 与冷 `BodyMir`，常驻热 `ItemTree`、签名与查询图）；CI 与自举门禁通过 `--no-daemon` 强制走无守护冷路径。
2. **OS 原生文件监听与 Revision 代次**：
   - 接入 macOS FSEvents、Linux inotify、Windows ReadDirectoryChangesW，文件变更直接推进工作区 `Revision` 并精确标脏对应 `fileText` 查询节点，跳过全目录遍历与全量哈希。
   - 监听队列溢出、目录改名或 git 分支切换时自动降级做一次快速快照对账；`overlays`（编辑器未保存内容）与 `preview` 仅在请求私有叠加层求值，严禁污染基线 `Revision` 或写盘。
3. **推测性后台预热（Speculative Pre-warm）**：
   - 收到文件保存事件后，在空闲工作线程以低优先级提前计算脏函数的 `checkBody → lowerSsaMir → Dev 对象`；后续新编辑到来时立即取消过时后台任务，真正触发 `build`/`test` 时直接命中内存结果。
4. **磁盘缓存降级为二级冷启动加速层**：
   - 保留现有内容寻址二进制磁盘缓存用于冷启恢复与跨项目复用，改为后台异步刷盘，不再阻塞热请求关键路径。

**验收**　对比常驻 `zenod` 与 `--no-daemon` 在快速连续编辑、撤销、文件增删、配置切换、并发请求下的诊断、IR 与运行行为完全一致；连续 256 轮编辑后 RSS/物理内存稳定受控无泄漏（沿用 [bench_editor_session.py](../../scripts/bench_editor_session.py) 扩展验收）。

---

### 支柱 4：极薄常驻后端 Worker（Dev 挂载 Cranelift + Test JIT + Release 挂载 `libLLVM`）

现有 [emitPipeline.zn](../../compiler/src/backend/emitPipeline.zn) 与 [link.zn](../../compiler/src/backend/link.zn) 为每个脏单元写临时 `.ll` 并 `fork/exec clang`，Dev `-O0` 代码生成慢且进程与文本 I/O 开销高。

1. **独立外置常驻后端进程 `zeno-backend-worker`**：
   - 作为独立随 SDK 发布的极薄工具二进制（Rust/C++ 封装，不含任何 Zeno 语言前端语义），由 `zenod` 启动并保活；主进程与 Worker 通过控制管道 + 共享内存（mmap）传输 `ZMirWire` 与编译结果，彻底消灭单次 `fork/exec` 和临时 `.ll`/`.o` 中转写盘。
   - Worker 内部常驻多线程池与预初始化的 Cranelift ISA / LLVM `TargetMachine`，按函数或细粒度单元流式并行产出目标对象。
2. **Dev 编译通道：Cranelift 单遍快速模式（默认）+ 可选 `TPDE` 极速插槽**：
   - 在 Worker 内实现 `ZMirWire → Cranelift CLIF` 线性降级器，Dev 默认启用**单遍快速寄存器分配（`regalloc_algorithm = single_pass`）与 `opt_level = none`**，关闭非必要中端 e-graph 重写，相比默认 Cranelift 再提速 2x~3x、相比 `LLVM -O0` 提速 **6x~12x**。
   - 严格复用 `ZMirWire` 携带的布局、对齐、`Sret`、大聚合块拷贝与 C ABI 描述，内存直接发射 Mach-O / ELF / COFF 目标文件字节流，覆盖主力开发架构 `aarch64` 与 `x86_64`（macOS / Linux / Windows）。
   - 在 Worker 架构上预留**可插拔快速后端接口**：在 Linux `x86_64`/`aarch64` ELF 目标上支持可选挂载 **`TPDE`**（直接单遍生成机器码，较 `LLVM -O0` 提速 10x~20x，可通过 `--backend=tpde` 启用）；遇到尚未覆盖的冷门目标、特殊属性或显式 `--backend=llvm` 时，自动路由至同一 Worker 内的 `libLLVM` 通道。
3. **Dev 测试与运行通道：Cranelift JIT 内存执行**：
   - `zeno test`（Dev 模式）与 `zeno run` 支持通过 `cranelift-jit` 直接在内存中编译变更函数、重定位并绑定预编译上游动态库/运行时符号执行，**彻底跳过目标文件落盘、系统链接器与 macOS codesign**。
   - 测试执行体在独立轻量隔离进程/子执行器中运行，确保用例 `panic`/段错误/超时不会影响 `zenod` 与后端 Worker 稳定性。
4. **Release 编译通道：常驻 `libLLVM` + 进程内 ThinLTO**：
   - Release（`-O3` / `-Os` / `-Oz` + ThinLTO）或显式 `--backend=llvm` 请求由同一 Worker 内的常驻 `libLLVM` 承接，直接从共享内存消费 `ZMirWire`（直接经 LLVM C-API 构 IR 或接收二进制 `.bc`），复用 ThinLTO 缓存并继续链接 `libzeno-runtime.bc`，彻底淘汰文本 `.ll` 与外部 `clang` 进程编译。

**验收**　Cranelift Dev 产物与 LLVM 产物通过全量 `tests/spec/`、C ABI/FFI、0/15/16/17 字节大聚合边界、嵌套枚举、析构清理与溢出检查矩阵；10 万行冷 Dev 代码生成阶段较 `clang -O0` 提速 >= 5x；单函数修改后 `zeno test` 端到端 p95 < 40 ms。

---

### 支柱 5：中端 Dev 多态泛型与 Dev 链接加速（动态库分层 + 极速链接器）

即使后端提速 5x~8x，全量泛型单态化仍会让冷构建工作量按 `泛型函数 × 类型组合` 膨胀，而全量静态链接上百个标准库对象会锁死增量 Dev 构建下限。

1. **中端 Dev 多态泛型降级（Swift Witness / Go GCShape 风格）**：
   - **语义层零妥协**：泛型类型检查、借用来源推导、透明效果传播、接口约束与契约验证仍在前端精确执行。
   - **Dev MIR 降级层去单态化**：针对常规类型参数泛型（优先覆盖 `core`/`alloc`/`std` 高频容器 `Vec`/`Map`/`Slice`/`Option`/`Result`/迭代器及常规用户泛型），在 Dev 模式下仅降级生成**一份多态 SSA MIR 函数**；每个类型参数对应一个编译期只读静态 `TypeDesc` 指针（包含 `size`、`align`、`dropFn`、`cloneFn` 及按稳定序排列的接口方法表），容器偏移与值搬运依据 `TypeDesc` 执行。
   - **安全回退与 Release 保真**：含 `const` 泛型参数、依赖编译期定长栈布局、跨 C FFI 或显式标记需特化的泛型自动回退单态化；Release 模式始终执行全量单态化与内联（并保留 [genericShare.zn](../../compiler/src/llvm/genericShare.zn) 的等价代码共享），零开销抽象承诺不变。提供 `--dev-mono` 逃生开关供排错与对照。
2. **Dev 全层级包动态库拆分（Dylib Split）**：
   - 不仅 Dev SDK 标准库（`core`/`runtime`/`alloc`/`std`）与第三方依赖包，**大型工作区内部的多包依赖**在 Dev 模式下也默认按包生成共享动态库（`.dylib` / `.so` / `.dll`）。修改单个业务子包时，仅重编并重链该子包自身的轻量动态库，避免在 100 万行规模下反复全量重链数十 MB 单体二进制（同时保留 `--dev-static-link` 回退静态链接）。
3. **细粒度对象与极速链接器**：
   - 配合 `zenod` 与 Cranelift，根包在 Dev 下按更细粒度对象缓存（降低单函数改动的重编半径），链接阶段默认优先选择 `lld` / `wild` / `mold`（条件允许时在后端 Worker 内通过库接口直调 `lld` 并行链接）。

**验收**　泛型密集工程的冷 Dev 构建实例化函数数下降 >= 50%，冷构建总时长 p95 < 1.0 s；单函数编辑触发 Dev 链接输入体量下降 >= 70%，端到端热构建 p95 < 60 ms；`Dev(多态泛型 + Dylib)` 与 `Dev(--dev-mono --dev-static-link)`、`Release` 三路运行行为完全一致。

---

## 四阶段渐进落地路线

为避免大爆炸式重写破坏现有 12.7 万行代码与自举门禁，按“先拆底座 → 再常驻与减链 → 再换后端引擎 → 最后泛型减法”四阶段推进，每阶段独立可合入、独立可回退：

| 阶段 | 核心交付 | 依赖前提 | 回退/对照开关 | 阶段收益里程碑 |
| --- | --- | --- | --- | --- |
| **阶段 1：底座解耦** | `ItemTree`、Per-Function 不可变 `BodyHir` / 原生 SSA `BodyMir`、原生拉取式 Query 引擎、`Sema` 零堆分配重构 + 编译器自举 PGO、可达优先惰性检查（`test --filter` / `--lazy`） | 无 | 逐查询灰度对照旧引擎、`--eager` | 热检查与增量重放大幅减负，纯前端吞吐提速 >= 3x，清理上万行外挂缓存胶水 |
| **阶段 2：常驻与轻链接** | `zenod` 按工作区守护进程 + OS 文件监听 + 推测预热 + SDK 与工作区多包 Dev 动态库分层 + `lld`/`wild`/`mold` | 阶段 1 | `--no-daemon`、`--dev-static-link` | 热 `check` / `context` 进入 **< 10 ms**，百万行多包热 Dev `build` 压入 **~120 ms** 级 |
| **阶段 3：常驻后端 Worker** | `ZMirWire` 协议、`zeno-backend-worker`（先接常驻 `libLLVM` 跑通全量自举与 Release，再接入 **Cranelift 单遍快速模式** + **Cranelift JIT `zeno test`**，并预留 Linux `TPDE` 插槽） | 阶段 1（SSA MIR）、阶段 2（常驻通信） | `--backend=llvm`、`--backend=tpde`、`--no-jit` | 热 Dev `build` **< 60 ms**、热 `test` **< 40 ms**、Release 提速 **2x~3x** |
| **阶段 4：Dev 多态泛型** | 中端 `TypeDesc` 多态降级（覆盖标准库核心容器与常规泛型）、SDK 预编多态标准库动态库 | 阶段 1（SSA MIR）、阶段 3（Cranelift/LLVM 消费多态 MIR） | `--dev-mono` | 10 万行冷 Dev **< 0.6 s**，100 万行冷 Dev 打入 **2.5 ~ 4.5 s** |

## 统一验证与门禁

每阶段合并前均须满足以下三类验证，按[性能手册](PERFORMANCE.md)每组采集不少于 30 个有效样本，报告中位数、p95、最慢值与峰值内存：

1. **端到端性能对照**
   - 沿用并扩展 [bench_compiler_edits.py](../../scripts/bench_compiler_edits.py)（覆盖冷构建、无修改、普通私有函数编辑、签名/布局编辑、泛型密集工程）与 [bench_editor_session.py](../../scripts/bench_editor_session.py)（覆盖 `zenod` 长期连续编辑的延迟与物理内存足迹）。
   - 新增 `zeno test` JIT 增量往返基准与 Release `-O3` ThinLTO 耗时对照基准，单列前端查询、MIR 降级、IPC 传输、后端代码生成、链接/JIT 各段耗时。
2. **多路径等价与 ABI 矩阵**
   - 对全量 `tests/spec/`、标准库测试与示例执行交叉验证：`Dev(Cranelift + 多态泛型 + Dylib)`、`Dev(Cranelift + --dev-mono)`、`Dev(--backend=llvm)`、`Dev(--no-daemon)` 与 `Release(LLVM ThinLTO)` 结果、退出码、内存安全、清理次数与 C ABI 边界完全一致。
   - 使用 [test_compiler_incremental_ir.py](../../scripts/test_compiler_incremental_ir.py) 校验局部编辑热路径与空缓存冷路径的 IR/产物确定性。
3. **自举与日常门禁**
   - 小步提交跑 [dev_verify.sh](../../scripts/dev_verify.sh) 与定向包测试。
   - 阶段合入跑完整 [verify_bootstrap.sh](../../scripts/verify_bootstrap.sh)（含 `--release` 跨代双不动点校验），确保自举链条全程稳定且不引入任何未受控的非确定性。
