# Zeno 形式化验证：语言、语法与工具链总体设计

**状态：已落地（V1–V5 及 P0–P2 全部能力已实现并纳入自举验收）。** 本文定义 Zeno 如何表达性质、统一表面语法、建立和检查证明，以及何时可以跨模块复用结论。后置契约子句（`requires`/`writes`/`decreases`/`ensures`）、`struct`/`enum` `[pub] invariant` 与 0 字节 `spec` 幽灵字段、循环 `invariant`/`decreases`、`spec fun`/`lemma fun`/`spec type`/`spec const`、`spec let`/`spec var`/`spec assert [by { ... }]`/`spec { ... }`、`trust assume`、`<==>`、`forall`/`exists`、内置逻辑类型（`Int`/`SpecSeq`/`SpecSet`/`SpecMap`）、统一强类型 Verification IR（`compiler/src/verify/`）、溢出检查纯 Zeno 确定性求解内核、全机器位宽与精确回绕语义、默认内置的 MIR CFG Loop-Cut 单公式 WP 与直接 MIR 检查消除、`mut` 可变借用 Prophecy 与区间帧 `writes a[lo..hi]`、泛型 Trait 契约派发与纯闭包摘要、`zeno verify` 极简 CLI、可选外部 SMT-LIB2 后端（`z3`/`cvc5`，含量词 `:pattern` 触发器）、默认内置的精确有界模型检测（BMC）、Tier 2 自动激活的独立纯 Zeno Z3 证明证书检查器、`Mutex<T>`/`await` 并发不变式验证、反例 `example` 合成、离线验证账本（`--emit-ledger`/`--check-ledger`）、Trust Ledger（`--audit-trust`）、`zeno query preview` 扩展兼容性检查（`writes_expanded`/`invariant_weakened`/`trust_added`）与 `zeno query context`/`lsp` 集成均已实现并由 `tests/spec/` 与 `scripts/test_formal_verification.py` 验收。相关规范见[契约](CONTRACTS.md)、[所有权与来源](SAFETY.md)、[CLI 契约](CLI_CONTRACT.md)和[语法](GRAMMAR.md)。

**核心目标：让库作者能说明一个操作对所有合法输入承诺什么，让调用者不看实现也能可靠地依赖这一承诺。** 第一个检验是：更换实现但保留承诺，调用方证明仍然有效；削弱承诺、扩大写入或新增信任假设，依赖它的证明必须失效。这个目标不依赖 AI、编辑器或在线服务。

## 1. 验证的单位是一条性质与双层架构

不把整个函数标成一个绿色的“已验证”。对于缓冲区读取，可以分别证明：访问不越界、没有 panic、成功结果按小端组合、短输入返回指定错误、函数终止。这五件事互不替代。一个总返回错误的实现可能不越界，一个永远循环的实现也不违反“正常返回时结果正确”。

| 性质 | 用什么描述 | 主要验证方式 |
| --- | --- | --- |
| 哪些操作合法 | 类型、所有权、借用来源、可访问位置 | 类型和借用规则；把合法访问作为值推理的前提 |
| 是否可能越界、溢出或 panic | 每个可能失败操作的安全条件及可达路径 | 路径事实、整数位宽与范围推理、效果推导 |
| 输入、输出及状态变化是否符合约定 | `requires`、`ensures`、`writes`、逻辑模型 | 函数体逐出口检查；调用点按公开摘要组合 |
| 循环、递归是否完成预期工作 | `invariant`、`decreases`、局部 `spec assert` / `lemma` | 分别证明部分正确性与良基终止性 |
| 底层实现是否符合上层模型 | 类型 `invariant`、抽象映射、外部窄规格 | 验证安全子集内实现；单列 `trust` 假设账本 |

先覆盖顺序代码与独占可变状态。共享内存并发、调度公平性、任意外部代码以及生成的机器码，均不能从顺序源码证明自动得到保证。

### 双层验证架构（Search 与 Check 分离）

为同时满足 Zeno 的**确定性优先 / 双不动点自举**原则与**深度功能正确性**需求，验证分为两层，共用同一套语言语法与证明义务（VC）定义：

1. **内置确定性门禁（`zeno check` / `zeno build`）**：纯 Zeno 实现、零外部依赖、100% 确定性且支持增量缓存。负责边界、算术溢出、`writes` 帧条件、基础前后置、类型表示不变式和线性循环归纳。普通构建的接受判定只依赖本层，绝不因机器是否安装求解器或超时波动而改变结果。
2. **深度证明后端（`zeno verify`）**：针对内置内核返回 `Unknown` 的复杂义务（位向量、序列/映射公理、受限量词、复杂算法正确性），按确定性编码导出至外部求解器（如 Z3 / cvc5，远期可选独立证明导出）搜索证明或反例。严格发布时须通过轻量确定性证书检查器重放或锁定验证账本，不得把黑盒超时当作反例，也不得将未检查项静默放行。

## 2. 唯一表面语法：后置契约子句与统一 `spec` 语义层

为避免语言长期并存两套契约写法与反复重构语法，表面语法按**唯一规范形式**一次性完整设计：

- **统一采用后置裸子句**（延续 v0.3 将 `@From` 迁入签名后 `from` 的设计），把契约放在签名、循环头和类型字段之后，彻底解决注解写在声明之前导致的**作用域倒置**（如引用尚未声明的参数、结构体字段或 `for` 循环变量）以及 `spec { ... } { ... }` 的相邻大括号视觉冲突；
- **唯一规范语法，无双轨并存**：所有函数与方法契约均使用签名后裸子句，语言内只保留一套清晰一致的写法；
- **语法一次到位，后端分期解锁**：词法、解析器、AST、`zeno fmt` 和 `Zeno.api` 一次性完整支持全部语法，语义层做完整名称解析与类型检查；尚未接入求解器的理论在验证期明确报 `Unknown`，绝不拒绝合法语法，也绝不悄悄跳过或误标已证。

### 2.1 最小正交概念集

整套表面语法只围绕 4 组概念组织，职责互不重叠：

1. **5 个后置契约子句**：`requires`、`ensures`、`writes`、`decreases`、`invariant`；
2. **1 个统一的零运行时修饰词 `spec`**：所有仅存在于规格与证明期、0 字节、0 运行时开销、不进入代码生成与 ABI 的声明与语句均使用 `spec`（`spec fun`、`spec type`、`spec const`、`struct` 内 `spec` 幽灵字段、函数体内 `spec let`/`spec var`/`spec assert`/`spec { ... }`）；
3. **1 个引理声明形式 `lemma fun`**：带验证证明体、导出其 `ensures` 结论的零运行时命题函数；
4. **1 个显式信任入口 `trust assume`**：强制把未证明假设绑定在 `trust` 关键字之下，自动进入 Trust Ledger 与零 `trust` 门禁。

> **与运行时 `assert` 的边界**：Zeno 现有内建 `assert(cond)` 是可能触发 panic 的**运行时检查**。函数体内的零运行时静态证明断言写作 `spec assert <expr> [by { ... }]`（仅在 `spec { ... }` 块或 `lemma fun` 函数体内部可直接写 `assert`），从语法上杜绝“把运行时检查误认为静态证明”或“把静态断言误认为运行时防御”。

### 2.2 词法与 EBNF 增量

- **新增词法符号**：仅 **1 个** —— `<==>`（`Iff`，逻辑当且仅当）。`==>`（`Implication`）与 `=>`（`FatArrow`）已存在于词法器中。
- **新增全局保留字**：**0 个**。`requires`、`ensures`、`writes`、`decreases`、`invariant`、`spec`、`lemma`、`forall`、`exists`、`assume`、`by` 均为上下文关键字，不破坏普通标识符命名空间。

```ebnf
// 1. 函数、接口方法与外部声明统一挂载 fnContract
function        = ("const" | "async" | "spec" | "lemma")? signature fnContract block? ;
foreign         = "trust" "extern" string signature fnContract ;
interfaceItem   = docLine* annotation*
                  ( associatedType
                  | ("spec" | "lemma")? signature fnContract block? ) ;

fnContract      = (NEWLINE* fnClause)* ;
fnClause        = "requires" specExpr
                | "ensures" specExpr
                | "writes" writeTargetList
                | "decreases" list(specExpr) ;

writeTargetList = "()" | list(writeTarget) ;
writeTarget     = place ("[" specExpr (".." | "..=") specExpr "]")? ;

// 2. 顶层或 impl 内的其他规格声明
specDecl        = "spec" (typeAlias | constant) ;

// 3. 类型表示不变式与 0 字节幽灵字段
recordMember    = docLine* visibility? "spec" ident ":" type
                | docLine* visibility? "invariant" specExpr
                | field ;
enumMember      = docLine* visibility? "invariant" specExpr
                | variant ;

// 4. 循环契约（while / for / loop 统一）
loopStatement   = "while" condition loopContract block
                | "for" access? pattern "in" expression loopContract block ;
loopExpr        = (label ":")? "loop" loopContract block ;
loopContract    = (NEWLINE* loopClause)* ;
loopClause      = "invariant" specExpr
                | "decreases" list(specExpr) ;

// 5. 普通函数体内的证明语句与信任假设
proofStmt       = "spec" ("let" | "var") pattern (":" type)? "=" specExpr
                | "spec" "assert" specExpr ("by" specBlock)?
                | "spec" specBlock
                | "trust" "assume" specExpr ;

// specBlock 与 lemma fun 函数体（已处于 spec 上下文，省略重复 spec 前缀）
specBlock       = "{" specStmt* "}" ;
specStmt        = ("let" | "var") pattern (":" type)? "=" specExpr
                | "assert" specExpr ("by" specBlock)?
                | "trust" "assume" specExpr
                | "if" specCondition specBlock ("else" (specBlock | specIf))?
                | "match" specExpr "{" specArm+ "}"
                | "while" specCondition loopContract specBlock
                | "for" pattern "in" specExpr loopContract specBlock
                | specCall ;

// 6. 规格表达式（解析器在 specDepth > 0 模式下启用，类似现有 exampleDepth）
specExpr        = quantifier | specIff ;
quantifier      = ("forall" | "exists") list(quantVar) "=>" specExpr ;
quantVar        = ident (":" type | "in" specExpr) ;
```

运算符优先级（由低到高）：`<==>`（不结合）< `==>`（右结合）< `||` < `&&` < 比较 / `is` < 算术与位运算。多行子句直接复用 Zeno 现有换行续行规则（二元运算符、`==>`、`<==>`、`,` 后自动续行，括号内忽略换行）。解析器接受任意顺序的子句，`zeno fmt` 与 `Zeno.api` 统一规范化为：`requires` → `writes` → `decreases` → `ensures`。

### 2.3 解析无歧义边界

| 语法位置 | 区分规则（至多 LL(2)） |
| --- | --- |
| 函数签名后 | 函数体必以 `{` 开头，无体声明下一项以 `fun`/`pub`/`pkg`/`type`/`const`/`///`/`@`/`}` 开头，与 `requires`/`ensures`/`writes`/`decreases` 不重叠 |
| 循环头后 | `while` 先解析 `condition`（消费名为 `invariant` 的变量），之后紧跟的 `invariant`/`decreases` 进入 `loopContract` |
| `struct` 体内 | `invariant` 后跟 `:` 为普通字段，否则为不变式；`spec` 后跟 `ident :` 为幽灵字段，后跟 `:` 为普通字段 |
| 顶层 / `impl` 内 | `spec` 仅后跟 `fun`/`type`/`const`、`lemma` 仅后跟 `fun` 时为修饰符 |
| 语句开头 | `spec` 仅后跟 `let`/`var`/`assert`/`{` 时为证明语句；普通 `assert(x)` 保持运行时语义不变 |
| `trust` 后 | `trust` 已有保留字身份，后跟 `assume` 与 `{`/`extern`/`impl` 无歧义 |
| 表达式内 | `forall` / `exists` 仅在 `specDepth > 0` 启用，普通代码仍可作变量名 |

### 2.4 完整写法示意

将下面的代码读为目标语法草图，不能直接交给现行编译器：

```zeno
// 1. 结构体表示不变式与 0 字节幽灵字段
pub struct Vec<T, A: Allocator = Global> {
    ptr: CPointer<T>
    len: USize
    cap: USize
    alloc: A
    spec ghostModel: SpecSeq<T>

    invariant self.len <= self.cap          // 私有表示不变式，不暴露入 Zeno.api
    pub invariant self.len() <= self.capacity()
}

// 2. 纯逻辑函数与引理（零运行时开销）
pub spec fun isSorted(s: SpecSeq<I64>) -> Bool {
    forall i in 0..s.len(), j in (i + 1)..s.len() => s[i] <= s[j]
}

lemma fun sortedMonotone(s: SpecSeq<I64>, i: Int, j: Int)
    requires isSorted(s)
    requires 0 <= i && i <= j && j < s.len()
    ensures  s[i] <= s[j]
{
    if i < j {
        assert s[i] <= s[j]
    }
}

// 3. 帧条件（writes）与循环归纳
pub fun clear(mut self)
    writes  self.contents
    ensures self.model().len() == 0
    ensures self.capacity() == old(self.capacity())
{
    ...
}

@Pure @NoAlloc @NoPanic @Total
pub fun binarySearch(data: Slice<I64>, target: I64) -> Option<USize>
    requires isSorted(data.model())
    ensures  result is Some(idx) ==> idx < data.len() && data.model()[idx] == target
    ensures  result is None ==> forall i in 0..data.len() => data.model()[i] != target
{
    var low: USize = 0
    var high: USize = data.len()
    while low < high
        invariant low <= high && high <= data.len()
        invariant forall i in 0..low => data.model()[i] < target
        invariant forall i in high..data.len() => data.model()[i] > target
        decreases high - low
    {
        let mid = low + (high - low) / 2
        let val = data.at(mid)
        if val == target {
            return Some(mid)
        } else if val < target {
            spec assert forall i in 0..(mid + 1) => data.model()[i] < target by {
                sortedMonotone(data.model(), i, mid)
            }
            low = mid + 1
        } else {
            high = mid
        }
    }
    return None
}

// 4. 外部 C 原语的窄规格（Trust Ledger 入口）
trust extern "C" fun allocateGlobal(size: USize, align: USize) -> CPointer<U8>
    requires align > 0 && (align & (align - 1)) == 0
```

### 2.5 规格语言边界与内置逻辑类型

- **可执行条件 vs 仅证明规格**：可执行子集读取无副作用且终止的值，只有保持同一语义并能实际生成运行时检查时才允许动态回退；仅证明规格允许逻辑模型、入口快照 `old(...)`、受限量词与 `spec fun`，不隐式复制运行时对象，不能影响分支、ABI 或析构。不可执行的逻辑命题绝不回退成空操作。
- **内置逻辑类型（仅 `spec` / 契约 / `lemma` 上下文可见）**：复用普通类型与方法语法，命名带 `Spec` 前缀以避免与 `alloc` 容器重名：
  - `Int`：任意精度数学整数 $\mathbb{Z}$。契约中整数运算按 `Int` 计算；生产代码固定位宽整数（`U8..USize`、`I8..ISize`）与 `Int` 的转换产生明确范围与溢出义务。
  - `SpecSeq<T>`：有限数学序列（`len()`、`[i]`、`slice(l, r)`、`push(v)`、`update(i, v)`、`concat(o)`、`contains(v)`）。
  - `SpecSet<T>`：数学集合（`contains(v)`、`insert(v)`、`remove(v)`、`union(o)`、`intersect(o)`、`len()`）。
  - `SpecMap<K, V>`：数学映射（`contains(k)`、`get(k)`、`insert(k, v)`、`remove(k)`、`keys()`、`len()`）。
- **类型与契约的分工**：类型能自然排除非法状态时优先用类型（如区分字节偏移与字符位置）；跨对象、依赖旧状态或涉及全称性质的关系才用契约。局部推理困难不能成为加强公共前置条件的理由。
- **局部 `by` 块作用域**：`assert P by { ... }` 的证明体仅用于证明 `P`，不把临时引理推导污染到外层上下文；当 `P` 为 `forall <vars> => Q` 时，量化变量及其域前提在 `by` 块内自动进入作用域。
- **递归逻辑函数健全性**：递归 `spec fun` 必须提供合法 `decreases` 以保证终止，防止循环定义引入逻辑矛盾。

## 3. 从程序到结论：统一 MIR/SSA 验证 IR

当前编译器存在双轨事实引擎（HIR 侧基于 `HirLocalId` 的 `facts.zn` 与 AST 侧基于字符串拼接的 `contracts.zn`/`contractFacts.zn`）。进入形式化验证阶段的首要架构重构是**彻底废除 AST 字符串遍历与双轨检查，在 MIR / SSA MIR 之上建立唯一的强类型验证中间表示（Verification IR）**：

1. **固定语义输入**。在类型、名称、所有权和来源解析并降级为 MIR/SSA 后生成强类型 `VcTerm` / `VcProp` / `Obligation`。词项直接绑定 `MirLocal`、字段/索引投影路径与 SSA 版本号，彻底消除字符串拼接与重新解析。控制流直接复用 MIR 的 CFG（覆盖短路、提前返回、`?`、`match` 守卫、循环回边、移动与清理），确保验证的程序与实际执行的程序具有完全一致的求值和失败次序。
2. **生成证明义务**。入口假设前置条件与实参类型 `invariant`；普通调用先求值一次，再验证实参满足前置条件；每个正常出口（包括 `None` 与 `Err`）分别验证后置条件、重建类型 `invariant` 并核对写入不越过 `writes` 范围。索引、窄化、除零和可能溢出的算术各自产生独立安全义务，显式记录机器位宽与数学整数之间的转换条件。
3. **更新状态与帧条件**。SSA 版本精确记录赋值与路径合流（Phi 节点只保留所有前驱共同成立的事实）。调用带 `mut` 实参的函数时，若被调者未声明 `writes`，保守失效对应可变位置及其别名依赖；若声明了 `writes`，仅失效覆盖范围内的事实并保留其余事实，随后按被调者 `ensures` 恢复结论（例如 `Map.atMut(slot)` 保持 `self.hasSlot(slot)` 与长度不变，同时不误保留被覆盖槽位的旧值）。动态派发按接口声明上界处理。
4. **分离“判定结果”与“编译处理”**。每条义务独立记录两个字段：
   - **判定状态**：`Proved`（已证明）/ `Refuted`（已证伪）/ `Unknown`（未知，含超时与未覆盖理论）；
   - **编译处理**：`Eliminated`（静态消除运行时检查）/ `RuntimeChecked`（保留运行时检查并计入 `Panic` 效果）/ `Rejected`（静态报错拒绝）/ `Assumed`（依赖 `trust assume` 或外部规格）。
   普通代码允许的动态检查不是静态证明；`@NoPanic` 或硬保证缺证据必须拒绝；不可执行的逻辑命题绝不回退为空操作。

每条验证记录保存：性质身份、源码范围、路径摘要、目标、依赖事实及版本、所用规则、目标平台位宽、信任假设清单和处理结果。假设来自 `trust assume` 或 `trust extern` 时，所有下游结论自动继承该假设并进入 Trust Ledger。同时必须检测**不可满足前提（Vacuous Truth）**并单列预警，防止不可达路径上平凡成立的后置条件掩盖缺陷。

## 4. 跨模块验证、增量缓存与标准库试点

区分三个产物：**公开契约**（进入 `Zeno.api`，规定调用者可以依赖的 `requires`/`ensures`/`writes`/`decreases`/`pub invariant` 与公开 `spec fun`）；**实现摘要**（记录推导的写入、效果与本次验证读取的依赖）；**证明记录**（绑定源快照、目标平台、规范版本、验证器版本与信任清单）。绝不因今天的实现碰巧未写某字段，就未经选择地把它发布为永久公开承诺。

- **接口兼容与增量复用**：对接口实现和公开演进，不得加强 `requires`、削弱 `ensures`、扩大 `writes` 或新增隐蔽 `trust` 假设；`zeno query preview` 的 `contractCompatibility` 与 `queryEngine` 缓存键同步覆盖上述维度与目标字长。
- **跨包对照基准**：沿用 [addLayoutSize 强契约](../../tests/spec/compile-pass/contractComposition.zn) 与 [弱契约](../../tests/spec/compile-fail/contractCompositionWeak.zn)。隐藏函数体后，前者仍允许调用者凭公开契约与常量完成组合证明；后者缺保证必须报错，绝不能偷看实现补足。
- **Trust Ledger（信任账本）**：`zeno check` / `zeno verify --audit-trust` 按包与公开函数汇总传递依赖的 `trust extern` 与 `trust assume` 清单，让安全代码层保持 100% 机器证明，把人工审查面积压缩到极窄原语。
- **标准库试点顺序（由简到繁）**：
  1. **`BitSet`**（[bitSet.zn](../../lib/zeno/alloc/src/bitSet.zn)）：体量小、已有大量契约，率先验证位运算 + 线性边界 + 长度不变式闭环；
  2. **`Slice` / `Vec` 与基础算法（`binarySearch`、`sort`）**：建立 `SpecSeq<T>` 模型、`len <= cap` 表示不变式、循环归纳与 `decreases`；
  3. **`Text`（UTF-8）**：建立字节序列与字符边界不变式，证明切片、拼接和去前缀保持合法 UTF-8；
  4. **`Map` + `MapSlot`**（[map.zn](../../lib/zeno/alloc/src/map.zn)）：建立 `SpecMap<K, V>` 模型与槽位生命周期/失效规律；
  5. **布局计算与二进制编解码**（如 `core.alloc` 对齐防溢出、`ZMirWire`/`BodyMir` 与网络解析）：证明零越界与往返一致性 `decode(encode(x)) == Ok(x)`；
  6. **编译器自狗食**：验证零 `trust` 编译器自身的 `Arena`/索引不越界与 MIR CFG/DropFlag 结构不变量。

## 5. 循环、递归、证书与 AI 协同

- **循环与递归**：普通有限范围 `for` 先自动合成界限与终止性；需要算法知识时使用显式 `invariant`、`decreases`、`spec assert ... by { ... }` 和 `lemma fun`。每个 `continue` 都须重建不变式，每个 `break` 单独检查出口；递归按调用图中的强连通分量（相互递归组）共同检查同一个良基序，满足良基下降的递归与 `while` 均可纳入 `@Total`。
- **可信基础（TCB）与差分核验**：可信基础包括源程序语义、MIR/VC 生成器、小型确定性检查内核，以及显式列出的外部模型和 `trust` 假设。外部 SMT 求解器只负责搜索；严格保证模式须由确定性内核重放证书或锁定验证记录。超时不是反例；当求解器给出模型反例（`sat`）时，将反例映射回源码参数值，生成可重放的 `example` / `expect` 用例并在沙箱执行以区分真实代码缺陷与规格过弱。证书检查无法排除义务遗漏或后端误编译，需结合注错回归、小域穷举与原生执行差分核验；自举字节一致检验确定性，不证明验证器健全。
- **与 `zeno query context` / AI 工作流的协同**：不将 AI 纳入可信基础。验证器通过 `zeno query context` 的结构化协议暴露未证义务、活跃事实、失效记录与反例，AI 或开发者据此补全 `invariant`、`spec assert` 和 `lemma`；只要通过确定性内核或证书检查，审阅者只需审核公开契约是否符合需求，不必信任证明的生成来源。

## 6. 交付顺序与发布门槛

| 批次 | 交付与验证方式 | 阻止发布的反例 |
| --- | --- | --- |
| V1 语法定型与 MIR 验证 IR | 一次性落地后置契约子句、`spec`/`lemma`/`trust assume` 与 `<==>` 解析/类型检查并迁移移除旧注解；废除 AST 字符串双轨，在 MIR/SSA 上构建强类型义务与纯 Zeno 确定性线性/等价类内核 | 删边界、换求值序、调用前清空 `Map`、整数边界溢出或前提矛盾空真仍标已证；不可检查项被静默放行；实参重复求值 |
| V2 帧条件、组合与信任账本 | 实现 `writes` 帧条件、公开摘要进 `Zeno.api`、增量验证缓存与 Trust Ledger；同一客户端分别使用源码和仅摘要的库 | 弱化 `ensures`、加强 `requires`、扩大 `writes`、改变目标字长或新增 `trust` 依赖后仍命中旧证明 |
| V3 归纳、类型不变式与数据抽象 | 点亮类型 `invariant`、循环 `invariant`/`decreases`、`spec fun`/`lemma fun` 与 `SpecSeq`/`SpecSet`/`SpecMap`；在 `BitSet`、`Slice`/`Vec`、`binarySearch`、`Text` 上端到端试点 | 去掉前缀不变式仍声称最早性、删除下降步骤仍声称终止、公开方法破坏类型不变式未报错或递归逻辑函数未检查终止 |
| V4 深度求解与证书生态 | 引入 `zeno verify` 外部 SMT 后端、反例转可执行 `example`、证书重放/锁定账本与 `zeno query context` 未证义务导出；并发另建资源协议与原子内存模型后再纳入 | 仅因机器安装求解器就改变 `zeno check`/`build` 结论；超时被误报为反例；未建模的共享写入被顺序规则忽略 |

每批均需固定报告 5 项硬指标：**按性质分类的已证/未知比例、注错反例的误放数（必须为 0）、规格与证明代码行数比、冷验/增量验证耗时、以及实际消除的运行时检查数与发现的真实缺陷数**。出现任何误放或跨目标错用证明即阻断发布，不能用总体证明率抵消。规范版本、目标配置、检查器版本、依赖契约指纹与信任清单均进入证明缓存键。

## 7. 大规模代码的形式化验证架构（V5 规模化演进）

将形式化验证从标准库示范扩展到十万行至百万行级工程，核心挑战不在单条公式的求解能力，而在**增量复用、求解吞吐、可控路径复杂度、内容级规格抽象与人工标注成本**。V5 按四个阶段递进演进：

### 7.1 V5a：工程规模化、并发缓存、可解释诊断与健全性门禁（现行落地）

1. **函数级内容寻址增量证明缓存（`vcCache`）**：
   - 每个函数的验证缓存键 `fnVerifyKey = Digest256(verifierSpecVersion, verifierEngineVersion, targetTriple, ptrBits, fnDefId, fnSourceSlice, ownerInvariants, ownerFieldWidths, modConsts, localWidths, resolvedCalls, resolvedEnumInits, contractSummaryDigest)`。
   - **关键解耦性质**：`contractSummaryDigest` 只摘要被调函数的公开契约（`requires`/`ensures`/`writes`/只读/保长/索引边界/返回位宽）、类型不变式、零参 getter 映射与枚举变体，**不包含任何普通函数体**。修改函数实现体而不改变其契约或 getter 语义时，包内其余全部函数直接命中磁盘缓存，实现 $O(\Delta)$ 增量验证。
   - 缓存记录保存相对于函数起始位置的字节与行偏移，在函数上方增删注释或代码后依然命中缓存并精确还原最新源码 `Span`。
   - `zeno verify` 默认启用缓存（与 `check`/`build`/`test` 一致，通过 `zeno clean` 或独立 `--cache-dir` 执行冷验）；文本与 `--json` 报告显式输出 `cachedFunctions` / `verifiedFunctions` 命中统计。
2. **常驻持久化 SMT 增量会话与义务级 SMT 缓存（`smt`）**：
   - 外部求解器（`z3 -in -smt2` / `cvc5 --incremental --lang=smt2`）改用长连接管道会话，通过 `(push 1)` / `(pop 1)` 与确定性回显分隔符复用单个求解进程，彻底消除每条义务建临时文件与 `fork/exec` 的开销；进程异常时自动重启或安全降级为单次调用。
   - 每条义务的 SMT 结论按 `Digest256(obligationContentHash, solverKind, solverVersion, timeoutMs)` 独立持久化缓存，二次验证仅对新增或改动的 `Unknown` 义务发起求解。
   - 支持 `--jobs N` 将未命中缓存的 SMT 义务按 worker 分片并行求解，最终严格按义务原序号写回以保证输出位级确定性。
3. **可操作失败归因诊断（Actionable Diagnostics）**：
   - 每条 `Unknown` / `Refuted` 义务附带面向人类与 AI 的 `hint` 字段（写入文本与 `--json` 报告），自动拆解未证出的合取/蕴含子目标、区分越界下界/上界、无符号下溢/上溢、除零、循环初始化/保持/下降失败，并识别经调用或循环 havoc 后的 SSA 版本以提示补充 `ensures` 或 `invariant`。
4. **AST-First 极速 IDE CodeLens**：
   - `zeno lsp` 的 `textDocument/codeLens` 走纯单文件 AST 解析路径（`< 5ms`），不阻塞等待冷包全量语义索引构建，且天然无单态化 `$` 重复条目。
5. **Soundness 对抗回归套件**：
   - 将系统性对抗负样例（越界差一、无符号下溢/上溢、`break` 提前出循环、无 `ensures` 可变调用、`writes` 越权、矛盾前置空真、构造破坏不变式、同字段修改不误保留旧值、缓存精确失效）纳入 `scripts/test_formal_verification.py`，要求误放数恒为 `0`。

### 7.2 V5b：MIR CFG 单公式 WP 编码与跨包持久化契约摘要（已落地）

- **MIR CFG 单公式 WP 引擎（`vcMirWp`，默认内置）**：直接运行于 `lowerHirToMir` 产出的 `MirFunction` CFG（`MirBasicBlock`、`MirLocal`、`MirPlace` 投影树）上：
  - 基于 Zeno 所有权语义实现精确 `MirPlace` 不相交判定（不同局部或分叉 `.Field(f1)`/`.Field(f2)` 投影保证无别名）；
  - 通过反向 CFG 记忆化编码每个基本块至多访问一次，将菱形 `SwitchInt` 合并为单条 $O(|V|+|E|)$ 弱前置条件公式 `(cond ==> wpT) && (!cond ==> wpE)`，彻底消除 $2^k$ 路径分裂。
- **跨包持久化契约摘要（`vcPkgSummary`）**：将包的契约摘要、结构体不变式、`spec fun` 定义、接口契约与方法属性持久化到 `<cacheDir>/verify/pkg-summary/<pkg>.zcs`；下游验证自动加载直接依赖的 `.zcs` 摘要而无需重扫上游 HIR 函数体。

### 7.3 V5c：内容级幽灵视图、SMT Array/BitVec 理论与接口里氏替换检查（已落地）

- **幽灵集合代数公理与受控 fuel 展开（`vcTheories`）**：
  - 自动按义务中出现的词项实例化 `SpecSeq`（`empty`/`push`/`update`/`slice`/`concat`/`len`/`[i]`）、`SpecMap`（`insert`/`remove`/`get`/`contains`）与 `SpecSet`（`insert`/`remove`/`union`/`intersect`/`contains`）公理；
  - 对非递归及带 `decreases` 的递归 `spec fun` 执行有界 fuel 展开（支持条件 `if c { a } else { b }` 定义方程），兼顾内置内核与外部 SMT 归纳证明。
- **SMT 理论补全（`smt`）**：
  - **Array 理论**：`.Index`/`.get` 编码为 `(select arr idx)`，`.update`/`.insert`/`.push` 编码为 `(store arr idx val)`，`.contains`/`.remove` 编码为 `(Array Int Bool)` 读写；
  - **精确 64 位 BitVec 理论**：`&`/`|`/`^`/`<<`/`>>`/`~` 通过 `(bv2int (bvand/bvor/bvxor/bvshl/bvlshr/bvnot ((_ int2bv 64) ...) ...))` 精确桥接至 Z3/cvc5 位向量求解器。
- **Trait / 接口里氏替换契约检查（`vcInterface`）**：对每个 `impl Target: Interface` 方法自动验证前置条件逆变（`iface.requires ==> impl.requires`）、后置条件协变（`(iface.requires && impl.ensures) ==> iface.ensures`）与帧写入收敛（`impl.writes ⊆ iface.writes`）。

### 7.4 V5d：分级验证、自动循环不变式推断与 AI-Verify 零幻觉闭环（已落地）

- **分级门禁（`--tier 0|1|2` 与 `Zeno.toml [verify]`）**：
  - **Tier 0**（默认）：安全检查自动消除，仅在存在 `refuted` 或账本漂移时失败；
  - **Tier 1**：额外阻断公开 API 契约、接口里氏替换、`writes` 帧及 `@NoPanic` 硬义务上的 `unknown`；
  - **Tier 2**：阻断任意 `unknown` 并禁止任何 `trust assume`（零作弊审计门禁）。
- **声音的自动循环不变式与私有辅助函数摘要推断（`vcInfer` / `vcHirTable`）**：
  - 对 `while` 循环分析单调步长（严格核验单赋值点防超步），合成候选上下界不变式并经内置求解器同时证明初始化与归纳保持后才注入循环体与出口；
  - 对无显式 `ensures` 的私有单返回纯辅助函数自动推导 `result == (...)` 局部摘要，降低人工标注税。
- **AI-Verify 零幻觉反馈闭环（`verify --json` + `context --function --json`）**：
  - 未证义务同时导出 `hint`、`suggestedClause`（可直接粘贴的候选 `requires`/`invariant`/`ensures`）与 `activeAssumptions`（当前活跃路径事实），报告摘要附带 `trustBudget`（`trustBlocks`/`trustAssumes`/`trustExterns`）与 `inferredInvariants` / `mirWpFunctions` / `bmcRefuted` / `proofsVerified` 统计。

## 8. P0–P2 健全性加固、MIR 主引擎、证书检查与并发验证（已落地）

- **P0-1 健全性系统加固**：函数级不变式门控（未证出循环/类型不变式或空真预警时禁止检查消除）；`SpecSeq`/`SpecMap`/`SpecSet` 公理与 SMT `(select/store)` 严格按 `VcCollectionKind` 类型守卫；`vcMirWp` 精确处理 `.Call` 可变实参 havoc、回绕算子隔离与不可变 `old(...)` 快照消除；严格递归 `decreases`（`0 <= d(callee) < d(caller)` 及字典序元组）；`vcInfer` 嵌套循环守卫与严格 AST 纯函数判定；`writes` 路径边界（`.`/`[`）、跨调用帧写入与 `for` 循环不变式初始化/保持检查；`.zcs` 仅缓存与加载已验证摘要（schema v2）。
- **P0-2 全机器位宽与精确回绕语义**：`solver.zn` 全面采用防溢出 `I64` 线性运算（`overflowed: Bool` 标记）；覆盖有符号 `+`/`-`/`*`/一元 `-`/`MIN/-1`、无符号 `*`（含 `<= 2^32 - 1` 乘积安全证明与精确 `U64_MAX` SMT 常量）与移位位数 `< bitWidth`；回绕算子（`+%`/`-%`/`*%`）精确编码为 N 位 SMT BitVec（`bvadd`/`bvsub`/`bvmul`），仅在证明不回绕时化简为数学整数运算。
- **P1-1 MIR CFG 单公式 WP 升级为主引擎**：默认开启并支持 Loop-Cut 环路切割 DAG 与 `lowerMir` 直接 MIR 检查消除（`st.subOp |= 128`）。
- **P1-2 `mut` 可变借用 Prophecy 模型与精确切片区间帧**：跟踪 `var r = mut place` / `v.atMut(i)` 与 MIR `.Borrow(.BorrowMutable)` 的 `curr`/`final` 值回写及别名帧检查，支持 `writes arr[lo..hi]` 区间范围证明。
- **P1-3 泛型 Trait 契约派发、纯闭包摘要与量词 `:pattern` 触发器**：在 `T: Interface` 调用点按参数多态直接实例化接口 `requires`/`ensures`；校验闭包体安全义务、跟踪捕获变量修改并推导纯闭包摘要；为 SMT 全称量词自动附加 `:pattern` 触发器。
- **P2-1 标准库核心容器 Tier 2 验证**：`core.slice.Slice.binarySearch`、`alloc.bitSet.BitSet` 全量方法、`alloc.vec.Vec` 与 `alloc.string.String` 核心方法（含固定长度 `Array<T, N>` 长度推导）在 `--tier=2 --solver=z3` 下实现 `0 refuted / 0 unknown / 0 trust assume`。
- **P2-2 默认内置的精确有界模型检测（BMC）与 Tier 2 独立证明证书检查器**：`vcBmc` 对含循环的 `unknown` 精确函数自动执行有界展开以定位真实循环缺陷并生成迭代反例；`smtProofCheck` 在 Tier 2 + Z3 模式下自动独立校验 Z3 `(get-proof)` S-表达式 DAG、`(asserted P)` 断言匹配、推理规则与 Farkas 系数，校验失败严格 fail-closed 降级为 `unknown`。
- **P2-3 并发与异步验证基础**：核验 `Mutex.new` 初始不变式、`m.lock()` 注入受保护 `T` 不变式、以及 `MutexGuard.unlock(move g)` 和词法作用域自动释放时的不变式重建；在 AST `.Await` 与 MIR `MirStmtKind.Suspend` 挂起点保守 havoc `self` 与共享状态，防止过期假设跨挂起点留存。
