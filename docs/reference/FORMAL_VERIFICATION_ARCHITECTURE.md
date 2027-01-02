# Zeno 形式化验证系统架构

本文档描述 Zeno 形式化验证子系统的实际包边界、模块职责、常驻并发与核验流水线、独立内核设计与工程验收门禁。语言语法与证明语义见[形式化验证规范](FORMAL_VERIFICATION.md)，命令行参数见 [CLI 契约](CLI_CONTRACT.md#210-zeno-verify)。

## 1. 包边界与依赖拓扑

形式化验证按职责严格拆分为三个库包与一个薄 CLI 入口，确保日常编译与深度验证解耦、最小证书内核零外部依赖：

```mermaid
flowchart TD
    Base["core + alloc"] --> Kernel["compiler/verifyKernel · 零 trust 最小证书内核 (< 3,000 LOC)"]
    Base --> Std["std"]
    Std --> Compiler["compiler/engine (compiler) · 前端/HIR/MIR/确定性基础验证/常驻控制面"]
    Kernel --> Verify["compiler/verify · 深度验证/ZPF1 发射/BMC/SMT 池/系统安全/LLVM TV"]
    Compiler --> Verify
    Compiler --> Worker["apps/llvm-worker · 隔离 libLLVM-23 子进程"]
    Compiler --> CoreApp["apps/zeno-core · 自举最小构建入口"]
    Compiler --> CLI["apps/cli (zeno / zeno daemon serve)"]
    Verify --> CLI
    CLI -. "SHM / IPC" .-> Worker
```

| 包 | 依赖 | 核心职责 | 隔离红线 |
| --- | --- | --- | --- |
| `compiler/verifyKernel` | 仅 `core` + `alloc` | `BigInt` 精确整数、Farkas 线性矛盾与整数切割、ZPF1 自然演绎与反驳证明核验演算（命题/德摩根/EUF/LIA/FarkasDerive/整序/Array/BitVec）、ZPF1 确定性线协议编解码、cvc5 Alethe 步骤检查 | **零 `trust`**、零 `std` IO/进程/网络、零 `compiler` 依赖、总代码量 `< 3,000` 行、自身 100% 自证通过 |
| `compiler/engine`（包名 `compiler`） | `core` + `alloc` + `std` | 契约语法解析与 0 字节规格擦除、确定性内置求解器（`solver.zn`）、VC 生成（`mirVcGen.zn`）、MIR CFG 单公式 WP 与检查消除（`vcMirWp.zn`）、函数/包级增量缓存、常驻 `DaemonHub` 回调槽与 LSP `zeno/proofState` | **不依赖 `compiler/verify` 也不依赖 `compiler/verifyKernel`**；普通编译不读取 `proofs/`，不启动外部 SMT 进程 |
| `compiler/verify` | `compiler` + `verifyKernel` + `std` | 全流程编排（`orchestrator.zn`）、`zeno verify` CLI 与 daemon 回调（`verifyCmd.zn`）、外置 `proofs/` 加载器、`PolyMir` 覆盖审计、传递信任闭合、SemVer 兼容检查、ZPF1 证书发射与缓存、BMC、受监管 `WarmSmtWorkerPool`、Z3/Alethe 独立证明检查、ZMM/并发/异步/平台/常时间分析、实时 LLVM TV、Ed25519 `.zpkg` 验证段与 `refInterp` 参考解释器 | 修改深度验证策略与搜索器时无需重编 `compiler/engine` 与 `apps/zeno-core`；不污染普通构建缓存 |
| `apps/cli` | `compiler` + `verify` | 统一 CLI 路由；启动 `zeno daemon serve` 时通过无环回调注入 `runVerifyDaemonCallback`，`zeno verify` 透明经 daemon 热路径执行 | 不直接链接 `libLLVM`；不绕过冻结结果修改义务 |

## 2. 模块组织

### 2.1 `compiler/verifyKernel/src/`（独立可信核）

| 文件 | 职责 |
| --- | --- |
| `bigInt.zn` | 任意精度有符号整数（`BigInt`），精确支持 `I64.MIN` 与无溢出乘加除模 |
| `farkas.zn` | 精确线性不等式规范化、`BigInt` Farkas 矛盾验证与整数切割（`applyIntegerCut`） |
| `zpf1.zn` | ZPF1 类型化 DAG 证明内核（含 `TrueIntro`、`FalseElim`、`NotOrElim`、`FarkasDerive`、`EqFromLeGe`、`NeFromStrict`、`GtFromGeNe`、`ArraySelectStoreSame`/`Diff`、`BvAndUpperBound`、`BvModWrap`）及 `cvc5` Alethe 步骤核验器（`verifyAletheProofText`） |
| `codec.zn` | ZPF1 确定性文本线协议编解码（`encodeZpf1` / `decodeZpf1`），用于磁盘缓存、账本与跨进程重放 |

### 2.2 `compiler/engine/src/verify/`（编译期确定性核心）

| 文件 | 职责 |
| --- | --- |
| `vcIr.zn` / `vcState.zn` / `vcHirTable.zn` | 强类型 `VcArena`/`VcTerm`/`VcProp`/`Obligation` IR、环境状态与 HIR 契约/不变式/getter 摘要表 |
| `vcLower.zn` / `vcChecks.zn` / `vcControlFlow.zn` / `vcPathFlow.zn` | AST/HIR 到 VC 降级、算术/位宽/边界/帧/循环与路径合流 Phi 连接、固定数组与常量长度传播、早退分支精准循环写入分析 |
| `vcSummaries.zn` / `vcTheories.zn` / `vcInfer.zn` / `vcInterface.zn` | 跨调用契约实例化、`SpecSeq`/`SpecSet`/`SpecMap` 公理、自动循环不变式推断（初始化+保持双证）与 Trait Liskov 检查 |
| `solver.zn` | 纯 Zeno 100% 确定性内置求解器（线性算术、同余闭包、位掩码/取模/移位/无截断窄化/常量除法、空真检测） |
| `mirVcGen.zn` / `vcMirWp.zn` | 函数/模块验证入口、LSP 过滤模块验证（`verifyResolvedModuleFiltered`）、MIR CFG 单公式 WP 补证与直接 MIR 安全检查消除 |
| `vcCache.zn` / `vcPkgSummary.zn` | 内容寻址函数级与 SMT 级磁盘增量缓存（支持相对源码偏移恢复行号）及跨包 `.zcs` 契约摘要读写 |

### 2.3 `compiler/verify/src/`（深度验证与系统安全编排）

| 文件 | 职责 |
| --- | --- |
| `orchestrator.zn` / `verifyCmd.zn` | 统一单发布点验证流水线、`zeno verify` CLI 入口与 `zeno daemon` 热回调（`runVerifyDaemonCallback`） |
| `proofsDir.zn` | `<pkg>/proofs/**/*.zn` 发现、纯证明声明门禁、`proof impl` 同包目标解析与外置引理验证 |
| `vcPolyMir.zn` / `vcTrustClosure.zn` / `vcSoundness.zn` | 独立 `PolyMir` 站点覆盖审计、调用图 SCC 传递信任闭合与依赖兑现、逻辑健全性（正性/擦除/空类型）与 SemVer 契约兼容检查 |
| `vcZpf1Emit.zn` | 为内置求解器与 MIR WP 已证义务合成 ZPF1 证书（支持 0 前提常量快路径、影响锥线性剪枝、德摩根拆解与构造器变体公理）并交由 `verifyKernel` 独立核验（带每义务内容寻址 `.zpf1` 磁盘缓存） |
| `vcBmc.zn` / `smt.zn` / `smtPool.zn` / `smtProofCheck.zn` | 有界反例搜索（BMC）、SMT-LIB2 编码与多核分片、受监管 `WarmSmtWorkerPool`（独立进程组 + RSS 水位监控 + 崩溃/超时整树回收）、Z3/Alethe 独立证书复核 |
| `zmmTheory.zn` / `concurrencyTheory.zn` / `platformTheory.zn` | ZMM 线性内存模型与权限信任审计、实时 MIR 锁守卫跨 `await` 与锁序环数据流检测、崩溃一致性与严格 IEEE-754、以及 `Secret<T>` 常时间非干涉检查 |
| `llvmTv.zn` / `evidenceOpt.zn` / `refInterp.zn` | Tier 2 实时 LLVM IR 翻译验证、显式证据优化资格与 RFC 8032 Ed25519 `.zpkg` 验证段签名/验签、以及支持结构体/数组/模块内调用的参考 MIR 解释器与差分健全性审计 |

## 3. 单一冻结发布流水线

所有验证入口经 `orchestrator.zn` 走同一冻结与发布路径，确保 CLI 文本、JSON 报告、账本、`.zcs` 摘要与 `.zpkg` 验证段严格同源：

```mermaid
flowchart TD
    In["锁定请求、源码与常驻/冷缓存快照"] --> Front["解析与全量 HIR 降级（含 proofs/ 外置证明）"]
    Front --> CoreVC["确定性 VC 生成、帧/不变式/常量时间检查"]
    CoreVC --> Mir["降级类型化 MIR → MIR CFG WP 补证"]
    Mir --> Zpf["ZPF1 证书合成 + verifyKernel 独立核验"]
    Zpf --> Sys["PolyMir 覆盖审计 + 实时 MIR 并发/异步安全分析"]
    Sys --> Search["按需 BMC 反例搜索 + WarmSmtWorkerPool + Z3/Alethe 证书复核"]
    Search --> Close["传递信任闭合 + 依赖兑现 + ZMM 信任审计 + Tier 2 实时 LLVM TV"]
    Close --> Freeze["冻结最终 VerificationReport 与等级判定"]
    Freeze --> View["CLI / JSON / 双向账本 / LSP Proof State"]
    Freeze --> Pub{"全包无过滤、无草稿覆盖层且策略通过？"}
    Pub -->|是| Atomic["原子提交内容寻址 .zcs 摘要与可选 Ed25519 .zpkg 验证段"]
    Pub -->|否| Diag["仅输出带明确范围与失败原因的诊断"]
```

关键不变式：
- **单一冻结与原子发布**：任何后处理（MIR WP、ZPF1 核验、BMC、SMT、并发分析、LLVM TV）均在冻结前完成；过滤验证、未保存草稿覆盖层或失败结果绝不覆盖全包 `.zcs` 摘要。
- **双向账本一致性**：`--check-ledger` 严格校验包身份、目标三元组、指针位宽、验证器版本、义务集合双向匹配、判定、信任依赖与证书摘要。
- **写集合与缓存失效**：所有方法写集合（含根、字段路径与区间）、契约子句、不变式、常量与目标位宽均进入版本化内容寻址缓存键；修改写集合或契约不会误命中旧证明。

## 4. 常驻热验证与并发调度

### 4.1 五级处理与统一核验

1. **增量缓存复用**：按稳定语义键查询函数级证明缓存、义务级 `.zpf1` 证书缓存与 SMT 缓存，支持源码行号偏移重映射。
2. **常驻热快照复用**：`zeno daemon serve` 通过无环回调 `DaemonVerifyCallback` 挂载 `runVerifyDaemonCallback`，与 `check`/`build`/`query`/`lsp` 共享每工作区不可变 `Shared<WorkspaceSnapshot>` 及内存 `FileSummaryCache`/`ModuleSummaryCache`（零 `libLLVM` 驻留；`proofs/` 不进入构建快照，编辑外置证明不失效普通构建）。LSP `zeno/proofState` 直接复用热 `LspRootSnapshot`（`OverlayIsolated`，零磁盘写入）。
3. **内置确定性快路径**：零外部进程启动，覆盖线性算术、位掩码/取模/移位/窄化、固定数组与常量长度、早退循环写入与 MIR CFG WP，并向 `verifyKernel` 输出可独立重放的 ZPF1 证书。
4. **按需系统安全分析**：按类型与代码特征激活 `Secret<T>` 常时间非干涉、MIR 锁守卫跨 `await` / 锁序环、ZMM 权限审计与 Tier 2 实时 LLVM TV。
5. **受监管并行外部求解（`WarmSmtWorkerPool`）**：以独立进程组启动 Z3/cvc5 进程池，按固定查询数与 RSS 上限轮换复用，超时或取消时整树终止回收，按确定性顺序归并结果并经 `smtProofCheck` / `verifyKernel` 复核。

## 5. 分发、证据优化与翻译验证

- **Ed25519 签名 `.zpkg` 验证段**：`evidenceOpt.zn` 将冻结后的验证摘要、配置指纹（目标三元组、指针位宽、语义版本）与 `.zcs` 摘要编码并写入 `ZPKC` v1 容器，使用 `compiler.cache.ed25519` 执行 RFC 8032 Ed25519 签名与验签；任意字段、目标或公钥篡改均直接拒绝。
- **确定性检查消除**：编译期仅基于已证明的安全边界与算术事实消除对应 MIR 检查站点（不按函数名或文本猜测定理），保证冷/热/无求解器构建产出逐字节一致的 IR 与原生产物。
- **实时 LLVM IR 翻译验证**：在 Tier 2 针对 `Interior<T>` 参数和严格 IEEE-754 浮点函数直接检查发射的 LLVM IR，拒绝非法别名属性、隐式 fast-math 与未授权 `@llvm.assume`。

## 6. 工程验收入口

所有核心能力与对抗性负例均由仓库自动化测试门禁持续验证：

```sh
# 1. 内核与深度验证包单元测试（含 BigInt/Farkas/ZPF1/Array/BitVec/Alethe、Ed25519 .zpkg、ZMM、并发与 refInterp 差分）
zeno test compiler/verifyKernel
zeno test compiler/verify

# 2. 全量形式化验证集成与对抗性健全性套件（覆盖写集合失效、传递信任、Farkas/ZPF1/Alethe、双向账本、daemon 热验、LSP proofState、并发、LLVM TV 与 stdlib/compiler 全量验证）
python3 scripts/test_formal_verification.py --compiler out/bootstrap/zeno

# 3. 完整双不动点自举与跨包测试门禁
scripts/verify_bootstrap.sh --release --compare-spec --verify-binary
```
