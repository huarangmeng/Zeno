# Zeno 形式化验证系统架构方案（V6 终局工程规划）

> **状态：目标设计（未实现部分不得按现行行为依赖）。** 本文是 [形式化验证规范](FORMAL_VERIFICATION.md#9-终局总体架构v6-目标设计全栈可验证与-proof-carrying-生态) 的配套工程架构详单，详细规划包拓扑拆耦、编译器极薄四原语内核、Zeno 形式化内存模型（ZMM）、`packages/verify` 内部单向流水线、五级极速验证漏斗、`zeno-daemon` 常驻协同、零编译税优化通道、全链路 TCB 闭环及 M1–M4 精确工程迁移清单。

---

## 1. 顶层包拓扑与物理拆耦架构

当前 `compiler/src/verify/`（19 个文件、约 786 KB）直接编译在自举编译器 `compiler` 内部，带来三大结构性矛盾：
1. 每次演进验证器或理论编码都要重编 `compiler` 并经受三阶段双不动点自举成本；
2. 重型 SMT/VCGen/BMC 代码与日常 `check`/`build`/`test` 热路径物理混编，既增大编译器体积，又增加模块耦合；
3. 证明检查内核（TCB）与复杂求解器/启发式路径在同一个包中，缺少物理依赖隔离。

### 1.1 目标工作区包 DAG

```mermaid
flowchart TD
    Std["lib/zeno/{core,alloc,std}（零编译器特例：PointsTo/RawMemPerm/ReadPerm/GhostInv/Secret）"]
    VK["packages/verifyKernel（< 3,000 LOC · 零 trust · 仅依赖 core+alloc · ZPF1 独立验票内核）"]
    Comp["compiler（自举纯编译内核 · 零 trust · 零 SMT 依赖 · 4 原语 + 多态 MIR + 0B spec 擦除 + MIR 优化消费）"]
    Ver["packages/verify（重型验证引擎 · vc/cache/fastpath/theories/solvers/tooling/refInterp）"]
    Dmn["packages/daemon（统一常驻服务 · 热 AST/HIR/MIR 池 + libLLVM 池 + VerifyResidentPool + 预热 SMT 池）"]
    Cli["packages/cli（统一用户工具链 zeno · 优先走 daemon，--no-daemon/CI 直连进程内）"]

    Std --> VK
    Std --> Comp
    VK --> Comp
    VK --> Ver
    Comp --> Ver
    Comp --> Dmn
    Ver --> Dmn
    Comp --> Cli
    Ver --> Cli
    Dmn -. "NDJSON IPC" .- Cli
```

### 1.2 五个包的严格职责与红线边界

| 包 | 依赖 | 允许 `trust` | 核心职责 | 严禁越界行为 |
| --- | --- | --- | --- | --- |
| `packages/verifyKernel` | `core`, `alloc` | **严禁（全 0）** | 定义并独立校验紧凑求解器无关证书 `ZPF1`、Ed25519/哈希完整性校验与传递性 `TrustLedger` 摘要核对 | 严禁依赖 `std` 进程/IO、`compiler`、任何 SMT 求解器或启发式搜索；总代码量红线 `< 3,000` LOC |
| `compiler` | `core`, `alloc`, `std`, `verifyKernel`（轻量只读验票） | **严禁（全 0）** | 词法/语法/类型/所有权 4 核心原语、跳过 `proofs/`、生成单态化前**多态类型化 MIR**、MIR→LLVM 0 字节 `spec` 擦除、消费只读 `VerifiedFacts`（经 `verifyKernel` 验票）做 MIR 检查消除与 LLVM 元数据发射 | 严禁包含任何 SMT-LIB 编码、Z3/cvc5 进程调度、BMC 展开、量词触发器、Spec Mutation 或特定库名硬编码表 |
| `packages/verify` | `core`, `alloc`, `std`, `compiler`, `verifyKernel` | `false`（仅子进程 IPC 复用 `std.process`） | 消费 `compiler` 多态 MIR 与 `.zcs`，执行五级验证漏斗、可插拔理论编码、多求解器调度、参考 MIR 语义解释器、差分 Fuzzing、反例实跑、LSP Proof State 与契约 SemVer 校验 | 严禁篡改 `compiler` 正常构建缓存域；任何证明通过结论必须经 `verifyKernel` 校验（Tier 2/3） |
| `packages/daemon` | `compiler`, `packages/verify` | 仅 `libLLVM` C API（已有） | 统一单实例多工作区常驻服务：同一份热 `AST/ItemTree/HIR/多态 MIR` 同时服务 `build`/`check`/`query`/`verify`，并托管常驻可轮换预热 SMT Worker 池 | 常驻缓存仅持有可逐出镜像，严禁把未发布草稿污染正式磁盘缓存 |
| `packages/cli` | `compiler`, `packages/verify` | 已有 `threadSafety` | 参数解析、命令分发、结果呈现；`zeno verify` 默认连 `zeno-daemon`，CI/`--no-daemon` 退回进程内 `packages/verify` | 不承载核心验证算法，仅做编排与格式化 |

### 1.3 自举与迭代收益
- `compiler` 移出 ~786 KB 的 `verify/` 实现后，自身代码体积立减 ~25–30%，三阶段双不动点自举（`scripts/verify_bootstrap.sh`）直接提速；
- 日常迭代验证理论、求解器优化、快路径或诊断工具只需重编 `packages/verify`，**0 次触碰 `compiler` 自举门禁**；
- `compiler` 消费 `.zpkg` 中上游证明或本地 `VerifiedFacts` 时只需调用 `< 3,000` LOC 的 `verifyKernel` 做线性微秒级验票，**完全不拉起任何求解器或重型验证代码**。

---

## 2. `compiler/` 极薄四原语内核与 `proofs/` 零解析隔离

为同时满足**极快编译速度**与**可维护性**，`compiler/` 不理解具体并发/内存/密码学理论，只稳定维护 4 个正交语言原语与 1 条物理隔离通道。

### 2.1 四个极小正交内核原语

| 原语 | 涉及阶段 | 精确实现边界 |
| --- | --- | --- |
| **原语 1：三态数据与严格线性所有权** | `parse` / `sema` / `lowerMir` | 1) 类型标记 `DataPhase { Exec, SpecCopy, SpecLinear }`；<br>2) `Exec` 代码禁止读取 `Spec*` 影响控制流或写物理内存；`Spec*` 代码禁止调用有副作用 `Exec` 函数；<br>3) `SpecLinear`（非 `copy` `spec struct/enum`）复接现有借用/移动分析，额外附加两条规则：① 离开作用域若未移出且未实现 `spec destroy` 直接报所有权错误（禁止隐式 drop）；② 无 `spec destroy` 的 `SpecLinear` 禁止作为泛型实参传入标记 `@MayLeak` 的可循环容器（如 `Shared<T>`）；<br>4) MIR→LLVM 边界按 `DataPhase != Exec` O(1) 彻底擦除局部、形参、结构体字段，不进入 `layoutCalc` 与 C ABI。 |
| **原语 2：证明作用域隔离** | `parse` / `sema` | 1) 支持 `spec assert P by { ... }`、`calc { ... }`（降级期脱糖为传递性 `assert ... by`）、`@Opaque` + `reveal(fn[, fuel])`、`@AutoLemma` + `trigger(expr)`；<br>2) 在 HIR/多态 MIR 中保留 `SpecBlockScope` 边界标记（隔离局部前提与展开定义），仅供 `packages/verify` 消费。 |
| **原语 3：预言借用、高阶与多态契约抽象** | `sema` / `lowerMir` | 1) 在 NLL 借用分析中，为每个 `mut` 参数、`-> mut T from ...` 单值借用返回、`MutSlice` / `mut view struct` 分配唯一 `ProphecyId`，在借用最后一次使用点（NLL end）发射一条零成本 `MirStmtKind.ResolveProphecy(id, originPlace, finalVal)`（LLVM 降级直接忽略）；<br>2) 类型检查支持 `spec` 内建 `final(place)`、`f.requires(...)`、`f.ensures(..., ret)`、接口 `lemma fun`、`dyn Interface` 契约投影以及 `@Total const fun` 在 `spec` 中的纯调用。 |
| **原语 4：多态类型化 MIR 导出（`PolyMir`）** | `lowerMir` / `bodyMir` | 1) 在泛型单态化**之前**截出稳定的 `PolyMirProgram`（含泛型类型参数、Trait 约束、`ContainsInterior` 标记、`Inhabited` 标记、全路径 `Drop`/`Cancel` 清理边、`Prophecy` 节点、契约与 `spec` 块）；<br>2) `build`/`test` 走原有单态化 + `polyGeneric` 后端路径；`packages/verify` 只消费 `PolyMirProgram`，从根源上确保**每个泛型函数全工程永远只验证 1 次**。 |

### 2.2 `src/` 与 `proofs/` 物理隔离协议（编译期 O(0) 税）

1. **目录与模块布局**：
   - 包目录允许与 `src/` 平级设立 `proofs/`（如 `lib/zeno/alloc/src/vec.zn` 与 `lib/zeno/alloc/proofs/vecProofs.zn`）；
   - `proofs/` 内文件只允许包含 `spec` 项（`spec fun`、`lemma fun`、`spec struct/enum/type/const`）及对 `src/` 项的外置证明附着（`proof impl Vec<T, A>`），严禁声明任何 `exec` 运行时函数、`static` 或导出符号。
2. **同包私有规格可见性**：
   - 在 `zeno verify` 模式下，`proofs/` 作为同包验证层加载，对同包 `src/` 内的私有字段、私有 `spec fun` 与私有辅助函数具有**只读规格可见性**，从而保证 `src/vec.zn` 无需暴露内部实现细节，也不必把几百行归纳证明塞进业务源码。
3. **日常构建零解析快路径**：
   - 在 `zeno check` / `zeno build` / `zeno test` / `zeno api` 下，包扫描器**直接跳过 `proofs/` 目录**（0 次 `stat`/读盘/词法/解析/类型检查）；
   - 对 `src/` 内部函数体里的重型 `spec { ... }` 与 `spec assert ... by { ... }` 块：词法层记录配对跨度，默认 `build` 路径**跳过其内部重量级语义分析与 MIR 降级**（仅校验签名级 `requires`/`ensures`/`writes`/`invariant` 以保持接口摘要完整；显式 `--check-spec` 或 `zeno verify` 才全量类型检查证明体）。
   - 结果：哪怕某包在 `proofs/` 积累 50 万行引理，`zeno check` 与 `zeno build` 的编译速度严格不受影响（退化 ≤ 2% SLA）。

---

## 3. Zeno 形式化内存模型（ZMM）与核心健全性编码

为消除“验证器认为安全、LLVM 编出 UB”或“逻辑学漏放证出 `false`”的隐患，全栈统一遵循单一权威 **Zeno Memory Model (ZMM)**：

### 3.1 严格 Provenance 与三层零字节内存权限

```mermaid
flowchart LR
    Alloc["Allocator.allocate"] -->|"产出"| Raw["RawMemPerm（allocId, base, len, align, byteInitMask）"]
    Raw -->|"splitAtByte / joinBytes（TaskCell / Arena / Slab）"| Raw
    Raw -->|"castToUninit（size & align 满足）"| Uninit["PointsTo<MaybeUninit<T>>"]
    Uninit -->|"ptrWrite(move v)"| Init["PointsTo<T>（全有效值，padding 仍标记 Uninit）"]
    Init -->|"ptrRead / dropInPlace"| Uninit
    Uninit -->|"intoRawBytes"| Raw
    Raw -->|"Allocator.deallocate（消耗权限）"| Freed["已释放（不可再访问）"]
```

- **严格 Provenance**：每个裸指针值逻辑上是二元组 `(allocId: AllocId, addr: USize)`；`PointsTo<T>` / `RawMemPerm` 绑定唯一 `allocId` 与存活边界 `[base, base + len)`。
  - `ptrFromAddr(alignOf::<T>())`（如 `Vec.emptyIn`）携带空/哨兵 `allocId = Invalid`，仅允许零字节读写（`len == 0`），解引用非零大小直接被拒绝；
  - 指针压缩 token（如 `runtime/src/task.zn` 的 18/46 位 slab 索引 token）通过 slab 权限表把索引映射回合法 `allocId` 权限，避免无根据整数转指针破坏 LLVM Provenance。
- **Padding 字节规则**：结构体填充字节在 `RawMemPerm` 掩码中恒为 `Uninit`，读取未初始化或 padding 字节作为已初始化值直接被验证器拒绝，与 LLVM `poison`/`undef` 语义 100% 对齐。

### 3.2 `Interior<T>`、全局 `static`/`Once`/TLS 与并发模型

| 语言构造 | ZMM 语义与 `VcIr` 编码规则 |
| --- | --- |
| **`Interior<T>`** | 类型系统静态推导布尔属性 `containsInterior(T)`（递归穿透结构体/枚举/数组字段）。凡 `containsInterior(T) == true` 的值以只读参数传递时，验证器**只保留句柄标识与绑定不变式，严禁假设前后值相等**；LLVM 后端同步禁止对该类型发射 `readonly` / `noalias`。 |
| **共享读与持久不变式** | `ReadPerm<T>`（携带分数份额 `frac ∈ (0, 1]`）支持分裂与合流：多个读持有者并发共享读取并保持值快照相等，合回 `frac == 1` 后恢复独占 `PointsTo<T>`；`GhostInv<I>` 为 `spec copy` 持久凭证，仅可在原子步（`openInv`）内打开并须在同一原子步末尾恢复 `I`。 |
| **RC11 弱内存序原子** | `Atomic<T>` 建模为每个原子位置维护有序写历史与线程局部视图（Thread View）；`Release` 写打包线性幽灵权限存入状态机，`Acquire` 读同步线程视图并取出对应权限（happens-before 边）；`SeqCst` 维护全局全序。支持验证 `Shared<T>` 引用计数与无锁队列。 |
| **`static` / `Once` / TLS** | 带 `invariant` 的 `static` 在编译期 `const` 初始化处验证不变式成立，自动提供全局 `spec copy GhostInv`；`Once` 通过单调状态机 `Uninit → Initing → Init` 释放持久 `GhostInv`；TLS 变量建模为“单线程独占槽位”，禁止经 `Send` 跨线程或跨 `await` 挂起点假定同一线程身份。 |

### 3.3 全退出路径 `destroy`、异步取消与双向 FFI

- **全退出路径析构**：`PolyMir` 显式保留正常退出、`?` 错误传播、部分初始化回滚和协程取消边的 `MirStmtKind.Drop`；验证器在每条 `Drop` 边验证类型不变式成立、调用 `destroy` 的 `requires` 并应用其 `ensures`（回收/转移内部线性权限）。
- **异步取消安全与活性**：
  - 每个 `MirTerminatorKind.AwaitCheck` 处强制检查：① 不持有不可挂起守卫（E0507 已防 `MutexGuard`）；② 所有暴露给外部/共享的不变式在挂起点前已恢复；③ 丢弃当前协程帧触发的所有局部 `destroy` 满足各自前置条件（取消安全）；
  - 活性（Liveness）通过带界良基序 `decreases` 与公平唤醒代币（`AsyncObligation`）证明在公平调度器下无活锁且终将推进。
- **双向 FFI 与重入**：
  - `Zeno → C`（`trust extern "C"`）：调用前必须先关闭任何可能被 C 回调重入观察到的共享/全局 `GhostInv`，再检验 `extern` 的 `requires`，调用后假设其 `ensures`（计入传递性 `TrustLedger`）；
  - `C → Zeno`（`@ExportC`）：默认视为未验证外部调用者，入口处不无条件假设 `requires`（要求入口生成运行时校验边界，或显式标注 `trust` ABI 契约并记入 `TrustLedger`）。

### 3.4 逻辑健全性静态防线（零 `false` 可证）

1. **全局终止检查（`decreases`）**：在跨包调用图上检查所有 `spec fun` / `lemma fun` 的强连通分量（SCC）；禁止在 `spec` 中通过高阶闭包、函数指针或 `dyn Interface` 构造无 `decreases` 保护的间接自递归（要求 `spec` 回调层级严格单调或无自指）。
2. **严格正性检查（Strict Positivity）**：递归 `spec struct` / `spec enum` 禁止将自身（或互递归兄弟类型）置于函数类型参数等逆变位置。
3. **空类型保护（`Inhabited(T)`）**：对泛型参数 `T` 编码的全称/存在量词不隐含“存在 `x: T`”假设；若函数接收无人居参数（如 `Never`），仅允许在确认运行时不可构造（含禁止 `trust` 凭空造 `PointsTo<Never>`）下做不可达推导。
4. **传递性信任账本（`TransitiveTrustLedger`）**：每条验证通过记录保存完整依赖的信任指纹集合 `trustDeps`（含自身及传递引用的 `trust` 块、`trust assume`、`trust extern`、`@ExportC trust`、上游 `.zpkg` 的未证锚点），严格区分 `PurelyProved`（空集）与 `ConditionallyProved`（非空清单）。

---

## 4. `packages/verify/` 内部单向流水线架构

`packages/verify/` 内部严守**单向数据流、小文件职责单一、理论模块可插拔、零循环依赖**：

```text
packages/verify/src/
├── api.zn                  对外唯一入口：VerifyRequest / VerifyReport / Level (L0–L3)
├── vc/                     [阶段 1] MIR → 规范化 VcIr（全单态化前多态输入）
│   ├── ir.zn               强类型、平台参数化 VcIr（含 Provenance/Interior/Inhabited/Prophecy 节点）
│   ├── polyLower.zn        PolyMirProgram → VcIr（含全路径 Drop/Cancel 与 Prophecy 归还方程）
│   ├── cfgWp.zn            单公式 CFG WP 生成 + 单义务切分（Per-Obligation Splitting）
│   ├── slice.zn            依赖锥最小裁剪（Cone-of-Influence）+ @Opaque/assert-by 作用域隔离
│   └── soundnessCheck.zn   静态健全性检查：全局 decreases SCC、严格正性、线性防泄漏检查
├── cache/                  [阶段 2] 0ms 缓存与跨包契约层
│   ├── fingerprint.zn      义务级规范化语义指纹 + 完整编译配置指纹（Target/Profile/OOM/Features）
│   ├── store.zn            本地内存 + 磁盘双层义务缓存（支持远端/CI 共享缓存键）
│   ├── zcs.zn              跨包契约摘要 .zcs 编解码与契约 SemVer 兼容性子类型判定
│   └── zpkgVerify.zn       Proof-Carrying .zpkg 验证段读写（委托 verifyKernel 验签验票）
├── fastpath/               [阶段 3] 纯 Zeno 微秒级原生快路径（拦截 ≥ 80% 义务）
│   ├── interval.zn         区间/溢出/位宽/非空抽象域
│   ├── linear.zn           纯 Zeno Simplex / Difference Logic / 同余闭包（吐 ZPF1 证书）
│   ├── sepFrame.zn         基于所有权与区域图的线性 PointsTo 分离与帧保持快路径
│   └── invSynth.zn         轻量自动循环不变式合成（索引单调/界/前缀/长度/帧模板）
├── theories/               [阶段 4] 可插拔独立理论编码器（实现统一 TheoryEncoder 接口，互不耦合）
│   ├── registry.zn         按本条义务实际触及的符号按需激活理论（零多余公理广播）
│   ├── liaBv.zn            无界 Int/Nat 与定宽 BV 精确混合编码 + --target portable 符号宽度
│   ├── arraySeq.zn         SpecSeq / SpecMap / SpecSet + 自动/手动 :pattern 触发器与循环 lint
│   ├── ieeeFp.zn           严格 IEEE-754 F32/F64 浮点理论（NaN/舍入模式/位重解释）
│   ├── linearHeap.zn       ZMM Provenance + RawMemPerm/MaybeUninit/PointsTo 分离公理
│   ├── rc11Sync.zn         ReadPerm/GhostInv + RC11 线程视图/Acquire-Release/锁序编码
│   ├── asyncCrash.zn       await 取消安全/活性 + IO 轨迹精化 + 崩溃一致性状态机
│   └── taintNif.zn         Secret<T> 常时间非干涉（双执行关系/污点流禁止分支、索引、除数依赖）
├── solvers/                [阶段 5] 高并发预热求解调度层
│   ├── pool.zn             常驻预热 Z3/cvc5 Worker 池（(reset) 复用 + 查询计数/RSS 无感热轮换）
│   ├── scheduler.zn        多核 LPT 工作窃取队列 + Z3/cvc5 Portfolio 竞速 + rlimit 确定性预算
│   ├── proofTranslate.zn   Z3 (get-proof) / cvc5 Alethe → 统一 ZPF1 证书翻译器
│   └── profiler.zn         Proof Profiler（量词实例化热点、rlimit 分布）+ 多 seed 稳定性检测
├── refInterp/              [阶段 6] VCGen 可靠性守护层
│   ├── zmmInterp.zn        极简参考 MIR 解释器（直接执行 ZMM：Provenance/Uninit/Drop/RC11 探索）
│   └── diffFuzz.zn         差分 Soundness Fuzzer（抓“实跑/解释器违约但 verify 误报 proved”）
└── tooling/                [阶段 7] 规格质量、反例与交互工具层
    ├── execCex.zn          Refuted 反例 → 合成临时 Zeno example 编译实跑交叉核验
    ├── specAudit.zn        全局公理 SAT 探针 + Spec Mutation 变异杀伤 + Unsat Core 冗余裁剪
    ├── factsExport.zn      产出只读 VerifiedFacts 表（仅含 0-trust + ZPF1 通过事实）
    └── lspView.zn          LSP Proof State InfoView 协议投影与 AI 修复上下文打包
```

### 4.1 理论按需激活机制（零全局公理污染）
`theories/registry.zn` 扫描单条切分后义务的依赖锥：
- 若某条义务只涉及整数下标和切片长度 → 只激活 `liaBv`（连数组/浮点/堆/并发公理一行都不发给 SMT）；
- 若某条义务涉及 `PointsTo` 但无原子操作 → 只激活 `liaBv + linearHeap`；
- 由此保证：即便未来 Zeno 具备 8 大高级理论模块，**任意简单函数的单条 SMT 查询体积与今天完全一致，绝不因系统变强而变慢**！

---

## 5. 五级极速验证漏斗与 `zeno-daemon` 常驻协同

为守住 **热增量 P50 < 150ms / P95 < 500ms、冷全量多核加速 ≥ 5x** 的硬红线，每条验证义务按成本递增依次穿透五级漏斗：

```mermaid
flowchart TD
    In["PolyMir 函数义务集"] --> L0{"L0 缓存与 .zpkg 命中？"}
    L0 -->|"命中（0ms）"| Done["返回已验结果 + ZPF1"]
    L0 -->|"未命中"| L1["L1 daemon 共享热 MIR + 依赖锥切片"]
    L1 --> L2{"L2 纯 Zeno 微秒级快路径 + 自动不变式合成"}
    L2 -->|"已证（≥80% · <0.1ms，直出 ZPF1）"| Store["写入义务缓存"]
    L2 -->|"需要通用 SMT"| L3["L3 微查询隔离：按需理论 + @Opaque + assert-by + rlimit"]
    L3 --> L4["L4 多核 LPT 工作窃取 + 预热热轮换 Z3/cvc5 池（必要时 Portfolio）"]
    L4 --> Check["packages/verifyKernel 独立核验 ZPF1"]
    Check -->|"通过"| Store
    Check -->|"失败"| FailClosed["Fail-Closed 降级 unknown / Refuted 触发反例实跑"]
    Store --> Done
```

### 5.1 `zeno-daemon` 常驻热验证架构
在现有单实例多工作区 `zeno-daemon`（[COMPILER_ARCHITECTURE.md](COMPILER_ARCHITECTURE.md)）中扩展两个轻量常驻组件：
1. **`VerifyResidentPool`（有界 LRU 内存池，与 `QueryResidentPool` 共享热工作区代次）**：
   - 文件保存时直接复用 `zeno-daemon` 已解析的热 `ItemTree`/`HIR`/`PolyMirProgram`，**0 次前端冷启**；
   - 内存中常驻函数/义务级指纹索引与热 `.zcs` 摘要，修改函数体内某条分支时仅重算受影响切片的指纹并重验脏义务。
2. **`WarmSmtWorkerPool`（预热可轮换进程池）**：
   - 默认按 `min(cpuCores, 8)` 维持预热 Z3（及可选 cvc5）长驻子进程，固定确定性参数（`smt.random_seed=0` 等），通过 `(reset)` 毫秒级复用，消灭 30–80ms/次的 `fork+exec` 冷启；
   - **状态污染治理**：每个 Worker 追踪 `queryCount`（默认上限 256 次）与 `rssBytes`（默认上限 256 MiB），到达阈值前由后台预热新替补 Worker 后无感替换旧进程，既保证 0ms 热启，又杜绝长期复用导致的内存增长或启发式状态漂移。

---

## 6. 零编译税优化通道、配置指纹与生态演化

### 6.1 验证驱动优化：MIR 优先，严禁滥用 `llvm.assume`

```mermaid
flowchart LR
    Ver["zeno verify / .zpkg"] -->|"产出（0-trust + ZPF1 验票 + ConfigFingerprint）"| VF["只读 VerifiedFacts 缓存"]
    Build["zeno build --release"] -->|"纳秒级查表 + verifyKernel 验票"| Match{"配置指纹 100% 匹配？"}
    Match -->|"不匹配 / 缺失"| Safe["保持全部安全检查（Fail-Closed）"]
    Match -->|"匹配"| MirOpt["MIR 级优化：直接删除已证永不触发的 bounds/overflow/null 检查与不可达 match 分支"]
    MirOpt --> LlvmMeta["LLVM 级轻量元数据：!range / nonnull / noundef / dereferenceable（禁止泛滥插入 llvm.assume）"]
```

- **为什么 MIR 优先**：直接在 MIR 删除死检查会**减少传给 LLVM 的 IR 指令总数**，实现“编译更快 + 生成机器码更快”双赢；而大规模发射 `llvm.assume` 反而制造副作用锚点，拖慢 LLVM 并阻塞 LICM/内联。
- **浮点严格保真**：凡标记或消费 IEEE-754 浮点证明的函数，LLVM 发射强制禁用 `fast-math` 与隐式 FMA contraction，杜绝优化器改变最后一位舍入推翻证明。
- **配置指纹绑定**：`ConfigFingerprint = Hash(TargetSpec, BuildProfile, OverflowSemantics, OomStrategy, FeatureFlags, CanonicalPolyMirHash)`；任意一位不符即 fail-closed 放弃激进优化，杜绝“验的不是编的”。

### 6.2 渐进验证等级（Level 0–3）与契约 SemVer 兼容门禁

1. **包/模块级验证等级（`Zeno.toml` 可配置）**：
   - `Level 0`：编译器默认所有权/视图/来源/效果安全；
   - `Level 1`：自动无越界/无溢出/无除零/无空解引用（`@NoPanic`，靠 L2 快路径几乎零手写规格）；
   - `Level 2`：容器不变式、内容视图与算法功能正确性（`src/` 契约 + `proofs/` 引理）；
   - `Level 3`：零黑洞系统级全栈证明（`trust` 权限验证 + 并发/异步/崩溃/常时间 + `ZPF1` 独立证书与 0-trust 审计）。
   - **渐进运行时边界**：当 `Level 0/1`（未证）代码调用 `Level 2/3`（已证）带强 `requires` 的函数时，编译器自动在调用边界插入轻量运行时断言，保障混合代码库安全边界无缝衔接。
2. **契约 SemVer 自动兼容性检查（`zeno api --check` / 发包门禁）**：
   - 对比旧版 `.zcs` 与新版 `.zcs` 的每个公开符号，调用快路径/SMT 检查子类型关系：`old.requires ==> new.requires`（不得收紧前置）且 `new.ensures ==> old.ensures`（不得放宽后置），破坏契约兼容时要求升级主版本号。

---

## 7. 全链路 TCB 收口与自证体系

终局下整个 Zeno 验证栈的信任链条每一环都有独立机械防线，没有任何环节依赖“祈祷不出错”：

| 链路环节 | 潜在风险 | 独立机械防线 | 是否进入 TCB |
| --- | --- | --- | --- |
| **外部 SMT 求解器（Z3 / cvc5）与 AI** | 求解器 Bug 误报 `unsat`；AI 幻觉造假证明 | 必须输出 `ZPF1` 证书并由 `packages/verifyKernel` 线性独立验票，失败 fail-closed | **否（退出 TCB）** |
| **`packages/verifyKernel`（`ZPF1` 内核）** | 检查内核自身有逻辑 Bug | 保持 `< 3,000` LOC、零 `trust`、零外部依赖，并对自身开启 Tier 2 自证 | **是（最小核心 TCB）** |
| **`packages/verify/vc/`（MIR → `VcIr`）** | 语义编码偏离 ZMM 导致误放（False Negative） | 参考 MIR 语义解释器（`zmmInterp`）+ 持续自动化差分 Soundness Fuzzing + 可执行反例实跑（抓 False Positive） | 持续差分机械守护 |
| **规格自身质量** | 空真前提、矛盾公理、过弱后置条件 | 全局公理 SAT 探针 + Spec Mutation 变异杀伤 + Fuzz 边界探针 + 传递性 `TrustLedger` | 自动门禁守护 |
| **后端布局、ABI 与 MIR→LLVM 降级** | 验证通过但后端编错机器码 | `layoutCalc` / `layoutAbi` 关键不变量自证 + MIR→LLVM 关键性质翻译验证 + 配置指纹绑定 | 后端收口守护 |
| **跨包供应链分发（`.zpkg`）** | 上游依赖篡改证书或隐匿 `trust` | ZPKC 容器新增签名验证段（Ed25519 签名 `.zcs` + `ZPF1` 摘要 + 传递性 `TrustLedger` + 配置指纹），下游 0ms 验签 | 密码学验真 |

### 7.1 `ZPF1` 证明证书紧凑格式（求解器无关）
- **结构**：Header（魔数 `ZPF1` + 版本 + `ConfigFingerprint` + 目标义务规范化哈希 + `TrustLedger` 摘要）+ 规范化命题/词项常量池（去重 DAG）+ 线性推理步序列（命题消解、EUF 等式同余、LIA Farkas 线性组合系数、BV 位爆破/重写规则、Array 读写公理、量词具体实例化替换表、经审计的 `TrustRef` 引用）+ 结论匹配锚点。
- **性能**：检查内核单遍线性扫描 DAG 验证每步规则，典型证书验证耗时 `< 0.5ms`，内存 O(证书大小)。

---

## 8. 现行文件拆迁映射与 M1–M4 工程实施矩阵

### 8.1 M1 第一步：`compiler/src/verify/` 19 个文件的精确拆迁映射

| 现行路径（`compiler/src/`） | 迁移目标 | 处理策略 |
| --- | --- | --- |
| `verify/smtProofCheck.zn` | `packages/verifyKernel/src/` | 抽离全部 `compiler`/求解器依赖，重构为 `< 3,000` LOC 纯净 `ZPF1` 检查内核 |
| `verify/vcIr.zn`, `vcLower.zn`, `vcMirWp.zn`, `mirVcGen.zn`, `vcControlFlow.zn`, `vcPathFlow.zn`, `vcChecks.zn`, `vcHirTable.zn`, `vcInterface.zn`, `vcState.zn`, `vcSummaries.zn` | `packages/verify/src/vc/` | 统一收口到单态化前 `PolyMirProgram` 入口，消除 AST/HIR 重复路径，补齐依赖锥裁剪与单义务切分 |
| `verify/vcCache.zn`, `verify/vcPkgSummary.zn` | `packages/verify/src/cache/` | 升级为义务级规范化指纹 + 配置指纹 + 传递性 `TrustLedger` |
| `verify/solver.zn`, `verify/vcInfer.zn` | `packages/verify/src/fastpath/` | 升级为微秒级特化快路径 + 轻量自动循环不变式合成，并吐出 `ZPF1` 证明步 |
| `verify/vcTheories.zn` | `packages/verify/src/theories/` | 按领域拆分为互不耦合的插件模块（`liaBv` / `arraySeq` / `ieeeFp` / `linearHeap` / `rc11Sync` / `asyncCrash` / `taintNif`） |
| `verify/smt.zn`, `verify/vcBmc.zn` | `packages/verify/src/solvers/` | 接入常驻可热轮换预热 SMT Worker 池、LPT 多核调度、Portfolio 赛马与 Proof Profiler |
| `verify.zn`, `cli/verifyCmd.zn` | `packages/verify/src/api.zn` + `packages/cli/` | `compiler` 彻底解除对 `verify` 的编译依赖；`packages/daemon` 接入常驻热 `VerifyResidentPool` |

### 8.2 M1–M4 量化验收门禁矩阵

| 里程碑 | 核心验收命令与量化门槛 |
| --- | --- |
| **M1** | 1) `scripts/verify_bootstrap.sh --release` 双不动点全绿且 `compiler` 编译时间较拆包前显著下降；<br>2) 基准工程加入 5 万行 `proofs/` 后 `zeno build` / `zeno check` 耗时波动 `≤ 2%`；<br>3) `zeno-daemon` 常驻单函数编辑增量 `zeno verify` 延迟 `P50 < 150ms`、`P95 < 500ms`；<br>4) 泛型 `Vec` 方法在多处实例化下仅产生 1 组多态义务；反例实跑复现率 `100%`；逻辑健全性对抗集（隐式互递归/非严格正性/空类型/线性泄漏/`Interior` 误不变）`0` 误放。 |
| **M2** | 1) `core`/`alloc` 核心容器（`Slice`/`Vec`/`String`/`BitSet`/`Map`/`base64`）含 `atMut`/`splitAt` 预言归还实现 Tier 2 内容级功能证明；<br>2) 基于 ZMM `RawMemPerm`↔`PointsTo` 验证 `Box`/`Vec`/`String`/`Arena`/`TaskCell` 与双向 FFI，核心容器 `trust` 人工信任面下降 `≥ 80%`；<br>3) `--target portable`（32/64 位）、契约 SemVer 兼容检查与 Spec Mutation 门禁全绿；全包 8 核并发加速比 `≥ 5x`。 |
| **M3** | 1) `Shared<T>`、`WakeSlot`/无锁队列、锁序、`async` 取消安全与活性、崩溃一致性、严格 IEEE-754 浮点、`ed25519` `Secret<T>` 常时间非干涉全绿；<br>2) 弱内存并发/取消/崩溃/侧信道对抗集 `0` 误放；多 seed `rlimit` 回归稳定性 `100%`。 |
| **M4** | 1) `packages/verifyKernel` `< 3,000` LOC、0 `trust` 且通过自身 Tier 2 自证，可独立验票 Z3 & cvc5 产出的 `ZPF1` 证书；<br>2) `refInterp` 差分 Soundness Fuzzer 连续压测 `0` 误放；<br>3) Proof-Carrying `.zpkg` 下游消费 `0ms` 验签复用；<br>4) 验证驱动 MIR 检查消除 + LLVM 元数据优化在核心容器/编解码 benchmark 上达到“已证版本 ≥ 无检查裸版本”性能；<br>5) `layoutCalc`/`layoutAbi` 自证与 MIR→LLVM 翻译验证全绿，全仓双不动点通过。 |
