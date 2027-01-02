# Zeno 形式化验证规范

本文说明 Zeno 形式化验证的语言表面语法、证明语义、独立证书内核、跨包组合规则、系统安全模型与工具链行为。具体命令参数以 [CLI 契约](CLI_CONTRACT.md#210-zeno-verify) 为准，日常编译期效果与事实规则见[契约与效果](CONTRACTS.md)，包边界与内部模块设计见[形式化验证架构](FORMAL_VERIFICATION_ARCHITECTURE.md)。

**核心目标是让库作者声明操作对所有合法输入的承诺，让调用者仅依赖公开契约即可完成可靠推理，并将不可消除的底层假设精确披露在传递信任账本中。** 更换实现但保留契约时，调用方推导可以复用；削弱后置、扩大写入、改变目标位宽或新增信任假设时，受影响的旧证明和发布结论必须立即失效。

## 1. 按性质验证与双路径边界

读取缓冲区同时涉及访问不越界、无 panic、返回值内容正确、错误分支符合约定以及函数终止等不同性质。这些性质互相独立，各自产生独立的证明义务和判定结果。

| 性质 | 语言表达 | 验证方式 |
| --- | --- | --- |
| 合法访问与资源生命周期 | 类型、所有权、借用来源、线性权限 | 类型与借用检查；为值推理提供无别名与初始化前提 |
| 安全无崩溃 | 数组/切片索引、整数溢出/窄化、移位范围、除零、`@NoPanic` | 路径事实、位宽与区间推理、MIR WP 消除检查 |
| 功能与帧契约 | `requires`、`ensures`、`writes`、逻辑模型 | 逐出口检查；跨调用与跨包按公开摘要组合 |
| 循环与递归正确性 | `invariant`、`decreases`、局部 `spec assert` / `calc` / `lemma` | 归纳初始化与每条回边保持、良基下降度量 |
| 底层内存与系统协议 | 类型 `invariant`、ZMM 权限、`Secret<T>`、锁守卫与异步边界 | 安全子集内静态验证，无法静态消除的边界记入传递信任账本 |

### 普通编译与深度验证

1. **`zeno check` / `zeno build` / `zeno test`**：仅运行编译器内置的确定性规则，**完全不遍历、不解析 `<pkg>/proofs/`**，不启动外部 SMT 求解器。无缓存、无外部求解器的全新机器始终给出完全一致的接受判定与代码生成结果。
2. **`zeno verify`**：加载 `<pkg>/src/` 与 `<pkg>/proofs/`，先经内置确定性求解器与 MIR CFG 单公式 WP 证明义务，再通过独立零 `trust` 证书内核 `verifyKernel` 核验可独立重放的证明，并按需执行有界反例搜索（BMC）、`WarmSmtWorkerPool` 外部 SMT 求解（Z3 / cvc5）、独立证书复核、并发/异步安全分析、ZMM 信任审计与 Tier 2 LLVM IR 翻译验证。

## 2. 表面语法与统一 `spec` 语义层

契约写在签名、类型定义或循环头之后，因此参数、字段和循环变量在契约子句中已处于作用域内。所有零运行时规格与证明设施统一由上下文关键字 `spec` / `lemma` / `proof` 组织，不引入新的全局保留字。

### 2.1 正交概念集

1. **5 个后置契约子句**：`requires`、`ensures`、`writes`、`decreases`、`invariant`；
2. **统一零运行时修饰词 `spec`**：所有仅存在于规格与证明期、0 字节、0 运行时开销、在 MIR→LLVM 边界彻底擦除的声明与语句均使用 `spec`：
   - 顶层 / `impl` 声明：`spec fun`、`spec type`、`spec const`、`spec struct`、`spec enum`；
   - 结构体幽灵字段与函数规格形参/实参：`spec field: T`、`spec [mut|move] param: T`、`call(..., spec [mut|move] arg)`；
   - 函数体内证明语句：`spec let`、`spec var`、`spec assert <expr> [by { ... }]`、`spec { ... }`；
   - 链式等式/不等式推导：`calc { ... }`（仅在证明块与 `lemma fun` 内启用）；
3. **引理与外置证明**：`lemma fun` 声明带证明体的零运行时命题函数；`proof impl Type` 在 `<pkg>/proofs/` 目录中为同包既有类型附着外置规格与引理；
4. **显式假设与展开控制**：`trust assume <expr>` 将未证明前提显式登记至信任账本；`@Opaque` 默认隐藏 `spec fun` 函数体，证明块内用 `reveal(fnName)` / `reveal(fnName, fuel)` 按需展开；`@AutoLemma` 声明按触发器局部广播的已证引理。

> **与运行时 `assert` 的边界**：`assert(cond)` 是可能触发 panic 的运行时检查；零运行时静态证明断言写作 `spec assert <expr> [by { ... }]`（在 `spec { ... }` 块或 `lemma fun` 体内可直接写 `assert`），语法上严格区分运行时防御与静态证明。

### 2.2 词法与 EBNF 规则

- 逻辑运算符：`<==>`（逻辑当且仅当，不结合）< `==>`（逻辑蕴含，右结合）< `||` < `&&` < 比较 / `is` < 算术与位运算。
- `zeno fmt` 与 `Zeno.api` 将函数契约规范化排序为：`requires` → `writes` → `decreases` → `ensures`。

```ebnf
// 1. 函数、接口方法与外部声明
function        = ("const" | "async" | "spec" | "lemma")? signature fnContract block? ;
foreign         = "trust" "extern" string signature fnContract ;
param           = access? "self" | "spec"? access? ident ":" type ;
callArg         = "spec"? ("mut" | "move")? expression ;

fnContract      = (NEWLINE* fnClause)* ;
fnClause        = "requires" specExpr
                | "ensures" specExpr
                | "writes" writeTargetList
                | "decreases" list(specExpr) ;

writeTargetList = "()" | list(writeTarget) ;
writeTarget     = place ("[" specExpr (".." | "..=") specExpr "]")? ;

// 2. 零字节规格声明与外置证明附着
specDecl        = "spec" (typeAlias | constant | record | enumeration) ;
proofImpl       = "proof" "impl" genericParams? type whereClause? "{" proofMember* "}" ;

// 3. 类型表示不变式与 0 字节幽灵字段
recordMember    = docLine* visibility? "spec" ident ":" type
                | docLine* visibility? "invariant" specExpr
                | field ;
enumMember      = docLine* visibility? "invariant" specExpr
                | variant ;

// 4. 循环契约（while / for / loop）
loopStatement   = "while" condition loopContract block
                | "for" access? pattern "in" expression loopContract block ;
loopExpr        = (label ":")? "loop" loopContract block ;
loopContract    = (NEWLINE* loopClause)* ;
loopClause      = "invariant" specExpr
                | "decreases" list(specExpr) ;

// 5. 函数体内的证明语句、链式推导与显式假设
proofStmt       = "spec" ("let" | "var") pattern (":" type)? "=" specExpr
                | "spec" "assert" specExpr ("by" specBlock)?
                | "spec" specBlock
                | "trust" "assume" specExpr ;

specBlock       = "{" specStmt* "}" ;
specStmt        = ("let" | "var") pattern (":" type)? "=" specExpr
                | "assert" specExpr ("by" specBlock)?
                | "calc" "{" calcStep+ "}"
                | "trust" "assume" specExpr
                | "if" specCondition specBlock ("else" (specBlock | specIf))?
                | "match" specExpr "{" specArm+ "}"
                | "while" specCondition loopContract specBlock
                | "for" pattern "in" specExpr loopContract specBlock
                | specCall ;

calcStep        = specExpr (";" | ("==" | "<=" | "<" | ">=" | ">" | "==>" | "<==>") specExpr ("by" specBlock)? ) ;

// 6. 规格表达式（在 specDepth > 0 上下文启用）
specExpr        = quantifier | specIff ;
quantifier      = ("forall" | "exists") list(quantVar) "=>" specExpr ;
quantVar        = ident (":" type | "in" specExpr) ;
```

### 2.3 内置逻辑类型与规格隔离规则

- **内置逻辑类型**（仅在契约、`spec` 与 `lemma` 上下文可见）：
  - `Int`：任意精度数学整数 $\mathbb{Z}$；生产代码固定位宽整数（`U8..USize`、`I8..ISize`）与 `Int` 转换时显式生成范围与溢出义务。
  - `SpecSeq<T>`、`SpecSet<T>`、`SpecMap<K, V>`：分别提供有限序列、数学集合与数学映射公理编码。
- **阶段与 0 字节擦除**：
  - 执行代码不可读取 `spec` 值影响控制流、内存布局、写入或析构；`spec struct` / `spec enum`、`spec` 字段与 `spec` 参数在 MIR→LLVM 边界按 0 字节擦除，不影响 C ABI。
  - 递归 `spec fun` 须提供良基 `decreases` 度量，递归规格类型检查严格正性，空类型禁止无依据存在见证，`@Total const fun` 须保持纯、无 panic 且与规格语义一致。
- **外置证明目录 `proofs/`**：
  - `<pkg>/proofs/**/*.zn` 仅允许 `spec`、`lemma` 与 `proof impl` 声明，禁止任何可执行函数、`struct`/`enum`/`const`/`static`/`extern`。
  - `proof impl Type` 仅允许附着到当前包内唯一确定的目标类型，具备同包私有字段的规格只读可见性。仓库在 `lib/zeno/core/proofs/`（含 `Slice.binarySearch` 功能正确性与 RFC 4648 `base64` 编解码双射引理）、`lib/zeno/alloc/proofs/` 与 `compiler/verifyKernel/proofs/`（ZPF1 线协议与演算健全性引理）维护外置引理集。

## 3. 义务生成、求解与独立证书核验

### 3.1 义务来源与确定性推理

验证器对每个函数构建覆盖入口前置、实参求值、写集合帧条件、算术溢出/回绕/移位/除零、数组与切片边界、类型不变式重建、循环初始化/保持/下降以及所有正常与错误出口后置条件的强类型 `VcTerm` / `VcProp` / `Obligation`。

- **内置确定性求解器**：支持规范化线性整数算术（含平台字长边界、最大系数 64 的 Fourier-Motzkin 消元与基于 GCD 的精确 Gomory 整数切割）、等式同余闭包、命题与蕴含分解、O(N) 路径合流 Phi 区间连接、跨字段更新与 Phi 合流的固定长度 `Array<T, N>` 与常量长度传播、完整 `loop`/`while`/`for`/`destroy` 与赋值左值索引检查、跨早期退出分支的精准循环写入分析、位掩码（`&`）、取模（`%`）、逻辑右移（`>>`）、安全左移（`<<`）、无截断窄化（`narrow`）以及任意正整数常量除法边界，同时自动检测矛盾前置条件并报告空真警告（`vacuityWarnings`）。
- **MIR CFG 单公式 WP**：对内置路径探索未能立即闭合的后置条件，直接在降级后的类型化 MIR 控制流图上构造单公式最弱前置条件并做有界迭代求解；同时为安全算术与边界站点执行 MIR 级检查消除。
- **独立覆盖审计（`PolyMir`）**：从降级后的 MIR/HIR 独立枚举必需检查站点（按 HIR 契约识别边界索引调用、规范化 Trait 实现方法名、排除测试 `example`），与最终报告中的义务列表及非 `@NoPanic` 运行时守卫保留集合（`blockedElimSpans`）逐项一对一比对，报告 `coverageRequired`、`coverageMatched`、`coverageMissing`、`coverageComplete` 与 `coverageDiagnostics`。
- **有界反例搜索（BMC）与外部 SMT**：对剩余 `Unknown` 义务默认执行有界反例搜索（可生成可复现反例输入）；开启 `--solver=z3|cvc5|auto` 时，通过受监管的 `WarmSmtWorkerPool` 进程池并行求解并支持离线义务级缓存。

### 3.2 独立零 `trust` 证书内核（`verifyKernel`）

`compiler/verifyKernel` 是完全独立于编译器与宿主 IO 的最小核验内核（仅依赖 `core` + `alloc`，**零 `trust`**，代码规模严格控制在 `< 3,000` 行以内，自身全部义务经自证 100% 通过）：

- **ZPF1 证明演算**：支持自然演绎与反驳双模式，覆盖命题逻辑（含 `TrueIntro`、`FalseElim`、`NotOrElim` 德摩根拆解）、EUF 等式与同余、基于任意精度 `BigInt` 的精确 Farkas 线性矛盾（`FarkasContradiction`）、自然演绎 Farkas 线性推导（`FarkasDerive`）、整序反对称与三分律（`EqFromLeGe`、`NeFromStrict`、`GtFromGeNe`）、整数切割（`IntCut`）、McCarthy 数组读写公理（`ArraySelectStoreSame`、`ArraySelectStoreDiff`）、位向量掩码上界与精确模 $2^w$ 归约（`BvAndUpperBound`、`BvModWrap`），以及显式白名单 `TrustRef`。
- **不信任提交者结论**：每一步均从已验证前驱步骤独立重算派生公式并校验全部边条件，强制拓扑 DAG 顺序、拒绝前向引用、环、越界引用、未解除局部假设及未授权前提。
- **条件证明与信任边界解耦**：对依赖上游未兑现契约的条件证明，`verifyKernel` 仍可独立重放调用方自身的逻辑推导（保留 `zpf1Certified = true`），同时保持 `action = assumed` 与非空 `unresolvedDeps` 严格阻断 Tier 2 检查消除；对含 `trust-assume` 公理的证明则一律禁止证书认证。
- **外部求解器证书复核**：Z3 `get-proof` 与 cvc5 Alethe 输出均经独立检验（包含精确 `BigInt` Farkas 重算与拓扑 DAG 校验，拒绝 `hole`/`trust`/未重放规则）。

### 3.3 结果维度与判定分级

每条义务独立记录四个维度：

| 维度 | 含义 |
| --- | --- |
| 逻辑状态 | `proved`、`refuted`、`unknown`（超时或无法解释的模型一律保持 `unknown`） |
| 独立核验 | `zpf1Certified` / `proofVerified`（是否经过独立内核逐步重放） |
| 信任与兑现 | `trustDeps`（传递信任路径）、`unresolvedDeps`（未兑现上游依赖），按此区分 `purelyProved` 与 `conditionalProved` |
| 编译动作 | `eliminated`、`runtime-checked`、`rejected`、`assumed` |

`--tier 0|1|2` 控制发布策略（可由 `Zeno.toml` `[verify]` 配置）：
- **Tier 0**：阻断 `refuted`、账本失配与策略禁止的 `trust assume`。
- **Tier 1**：额外阻断被标记为 `rejected` 的未证硬义务（如 `@NoPanic`、契约与帧违约）。
- **Tier 2**：阻断任意 `unknown`、空真警告与 `trust assume`，启用外部证书严格复核与实时 LLVM IR 翻译验证。

## 4. 跨包组合、传递信任与签名分发

1. **三类产物分离**：公开契约进入 `Zeno.api`；包级验证摘要写入 `.zcs`（内容寻址且仅在全包验证结果冻结后原子发布）；每条义务按稳定内容指纹缓存并可导出/离线核对双向账本（`--emit-ledger` / `--check-ledger`）。
2. **传递信任闭合**：沿调用图与跨包 `.zcs` 传播 `trust-block`、`trust-extern` 与 `trust-assume` 依赖，任何缺失上游兑现证据的调用记入 `unresolvedDeps`，不会静默降级为无条件证明。
3. **契约兼容检查（SemVer）**：检查接口实现（Liskov 替换）与契约演进满足 `old.pre ==> new.pre`、`old.pre && new.post ==> old.post` 及 `new.writes ⊆ old.writes`。
4. **签名 `.zpkg` 验证段**：`ZPKC` v1 编译包归档支持内嵌规范化验证段并通过 RFC 8032 Ed25519 签名绑定包名、目标三元组、指针位宽、配置指纹、覆盖状态与 `.zcs` 摘要；篡改任意配置、目标或公钥均拒绝验签。

## 5. 系统级安全模型与翻译验证

- **Zeno 内存模型（ZMM）**：`core.verifySpec` 提供真正的 0 字节 `spec struct` 线性权限类型（`RawMemPerm`、`PointsTo<T>`、`SlicePerm<T>`、`ReadPerm<T>`），标准库核心容器（`Allocation`、`ArenaRegion`、`ArenaHandle`、`Box`、`Vec`、`VecIntoIter`、`String`、`VecDeque`、`RequestArena`、`RequestArenaRef`、`Shared`、`JsonObject`）通过 `spec perm` 幽灵字段绑定权限，在 HIR→MIR→LLVM 边界按 0 字节彻底擦除（与未标注实现产出逐字节一致的 LLVM IR 与零运行时性能开销），并由 `zmmTheory` 对信任账本自动标记 `[zmm-perm-governed]`。
- **并发与异步安全**：在降级后的 MIR CFG 上运行前向位掩码数据流分析，精确跟踪 `MutexGuard` / `RwLock*Guard` 的获取与显式消费/解锁（包括 `MutexGuard.unlock(move g)`、`Drop`、`Deinit`、`StorageDead`、`SetDropFlag`），静态证伪跨 `await` / `Suspend` 持有锁守卫（`conc-guard-held-across-await`）与静态锁序环（`conc-lock-order-cycle`）。
- **常时间非干涉**：对携带 `Secret<T>` 参数的函数检查禁止秘密依赖条件分支与秘密索引访存。
- **实时 LLVM IR 翻译验证（Tier 2）**：针对包含 `Interior<T>` 参数或严格 IEEE-754 浮点的函数检查实际发射的 LLVM IR，确认不存在对 `Interior<T>` 的非法 `readonly`/`readnone` 属性、无隐式 fast-math 标志且无未授权 `@llvm.assume`。
- **参考 MIR 解释器（`refInterp`）**：以严格受检整数算术、移位范围检查、结构体/数组投影与边界检查以及模块内调用语义执行 MIR 函数，用作差分健全性神谕，核对“静态已证安全”与实际执行轨迹零冲突。

## 6. 常驻热验证与 IDE 交互

- **`zeno daemon` 常驻热验证**：`zeno verify` 默认经纯 Zeno 常驻服务执行，通过无环回调注入共享工作区 MVCC 不可变快照与内存 `FileSummaryCache` / `ModuleSummaryCache`，避免重复解析未变动的上游标准库；编辑器未保存草稿（`OverlayIsolated`）严格隔离且绝不写入正式磁盘缓存。
- **LSP `zeno/proofState` 与 VS Code 集成**：`zeno lsp` 直接基于内存中已热的 `LspRootSnapshot` 响应 `zeno/proofState` JSON-RPC 请求（支持按 `function` / `symbol` 或光标行号定位），返回结构化义务列表、当前有效前提、ZPF1 证书状态、修复建议与信任依赖，零磁盘写入；[VS Code 扩展](../../editors/vscode/README.md) 实时消费该接口，提供状态栏统计、逐行内联证明徽章、悬停前提/证书视图以及一键应用 `suggestedClause` 快速修复。

## 7. 可信计算基础（TCB）与诚实边界

独立证书内核将内置快速路径与已覆盖外部求解器规则的推导过程移出推理搜索 TCB，但以下部分仍处于端到端可信边界内并需由配套门禁共同约束：

| 层次 | 已提供的机器依据 | 仍需信任的范围 |
| --- | --- | --- |
| 源码 → HIR → MIR | 类型/借用/效果检查、规格 0 字节擦除测试、双不动点自举 | 编译器前端与 MIR 降级实现本身 |
| MIR → 逻辑目标 | `PolyMir` 独立覆盖审计、`refInterp` 差分测试、对抗性负例套件 | VC 编码语义定义与未覆盖的动态/异步细节 |
| 逻辑目标 → 结论 | `verifyKernel`（`< 3,000` 行、零 `trust`）独立重放 | `verifyKernel` 实现及尚未纳入独立证书重放的非线性/量词规则 |
| MIR → LLVM IR → 原生码 | Tier 2 实时 LLVM TV、运行时 ABI 测试、原生执行对照 | LLVM 优化与后端代码生成、链接器、宿主 OS 与硬件 |
| 跨包分发 | `.zpkg` RFC 8032 Ed25519 签名校验与配置指纹绑定 | 公钥信任策略与签名验证实现 |
