# Zeno 形式化验证：语言、语法与工具链总体设计

本文区分现行能力、要求达到的保证和后续设计。§1–2 给出分层与语言规则，§3–5 定义证明和发布的正确性要求，§6–8 说明现有验证范围与缺口，§9 保留 V6 全栈终局目标并规定交付顺序。具体迁移与验收见[架构方案](FORMAL_VERIFICATION_ARCHITECTURE.md)。现行命令和语法以 [CLI 契约](CLI_CONTRACT.md#210-zeno-verify)、[契约与效果](CONTRACTS.md)、[语法](GRAMMAR.md)和[所有权与来源](SAFETY.md)为准。

**核心目标是让库作者说明一个操作对所有合法输入承诺什么，让调用者不看实现也能可靠地依赖这一承诺。** 更换实现但保留承诺，调用方基于契约的推导应可复用。削弱承诺、扩大写入或新增信任假设时，依赖它的旧发布结论必须失效。这个目标不依赖 AI、编辑器或在线服务。

## 1. 按性质验证

读取缓冲区涉及访问不越界、没有 panic、成功结果按小端组合、短输入返回指定错误和函数终止五项性质。这五件事互不替代。一个总返回错误的实现可能不越界，一个永远循环的实现也不违反“正常返回时结果正确”。

| 性质 | 用什么描述 | 主要验证方式 |
| --- | --- | --- |
| 哪些操作合法 | 类型、所有权、借用来源、可访问位置 | 类型和借用规则；把合法访问作为值推理的前提 |
| 是否可能越界、溢出或 panic | 每个可能失败操作的安全条件及可达路径 | 路径事实、整数位宽与范围推理、效果推导 |
| 输入、输出及状态变化是否符合约定 | `requires`、`ensures`、`writes`、逻辑模型 | 函数体逐出口检查；调用点按公开摘要组合 |
| 循环、递归是否完成预期工作 | `invariant`、`decreases`、局部 `spec assert` / `lemma` | 分别证明部分正确性与良基终止性 |
| 底层实现是否符合上层模型 | 类型 `invariant`、抽象映射、外部窄规格 | 验证安全子集内实现；单列 `trust` 假设账本 |

先覆盖顺序代码与独占可变状态。共享内存并发、调度公平性、任意外部代码以及生成的机器码，均不能从顺序源码证明自动得到保证。

### 日常编译与深度验证

1. `zeno check` / `build` 使用确定性的内置规则。普通构建在空缓存、无外部求解器、没有运行过 `verify` 的机器上也必须独立完成。基础合法性、效果、可执行检查与 `@NoPanic` 的判定由[事实系统](CONTRACTS.md#4-事实系统)规定。
2. `zeno verify` 可增加有界反例搜索（BMC）、外部 SMT 求解和证明检查。搜索可以失败、超时或找到候选证明。只有核验了目标命题、适用前提和推理步骤，才能签发独立证明。账本一致性、证书重放、程序实跑分别回答不同问题。

现行版本已有两类入口，仍共用编译器包中的验证实现。下述发布要求尚未全部满足，详见[现行限制](#8-现行限制与-m0-发布门槛)。

## 2. 唯一表面语法：后置契约子句与统一 `spec` 语义层

契约跟在签名、类型字段或循环头之后，因此参数、字段和循环变量在子句内已有定义。规格与引理使用统一的 `spec` / `lemma` 表面语法。名称解析、类型和所有权错误按语言规则诊断。合法但求解器不支持的性质必须显式保留为未知，不能漏掉义务。下面的 EBNF 是对[现行语法](GRAMMAR.md)的局部说明。§2.4 是完整写法的目标示意，V6 新增的候选语法集中在 §9.2。

### 2.1 最小正交概念集

表面语法按以下四组概念组织。

1. **5 个后置契约子句**：`requires`、`ensures`、`writes`、`decreases`、`invariant`；
2. **1 个统一的零运行时修饰词 `spec`**：所有仅存在于规格与证明期、0 字节、0 运行时开销、不进入代码生成与 ABI 的声明与语句均使用 `spec`（`spec fun`、`spec type`、`spec const`、`struct` 内 `spec` 幽灵字段、函数体内 `spec let`/`spec var`/`spec assert`/`spec { ... }`）；
3. **1 个引理声明形式 `lemma fun`**：带验证证明体、导出其 `ensures` 结论的零运行时命题函数；
4. **显式假设语句 `trust assume`** 使未证明前提可定位。它与 `trust` 块、外部规格等均须进入信任账本，传递记录的现行限制见 §8。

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

下面是一份目标语法草图，包含尚待验收的组合，不能直接交给现行编译器。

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

- **动态回退的边界。** 可执行子集读取无副作用且终止的值，只有保持同一语义并能实际生成运行时检查时才允许动态回退；仅证明规格允许逻辑模型、入口快照 `old(...)`、受限量词与 `spec fun`，不隐式复制运行时对象，不能影响分支、ABI 或析构。不可执行的逻辑命题绝不回退成空操作。
- **内置逻辑类型**仅在 `spec`、契约和 `lemma` 上下文可见。下列数学语义是编码必须满足的要求，具体求解范围见 §7。
  - `Int`：任意精度数学整数 $\mathbb{Z}$。契约中整数运算按 `Int` 计算；生产代码固定位宽整数（`U8..USize`、`I8..ISize`）与 `Int` 的转换产生明确范围与溢出义务。
  - `SpecSeq<T>`：有限数学序列（`len()`、`[i]`、`slice(l, r)`、`push(v)`、`update(i, v)`、`concat(o)`、`contains(v)`）。
  - `SpecSet<T>`：数学集合（`contains(v)`、`insert(v)`、`remove(v)`、`union(o)`、`intersect(o)`、`len()`）。
  - `SpecMap<K, V>`：数学映射（`contains(k)`、`get(k)`、`insert(k, v)`、`remove(k)`、`keys()`、`len()`）。
- **类型与契约的分工**：类型能自然排除非法状态时优先用类型（如区分字节偏移与字符位置）；跨对象、依赖旧状态或涉及全称性质的关系才用契约。局部推理困难不能成为加强公共前置条件的理由。
- **局部 `by` 块作用域**：`assert P by { ... }` 的证明体仅用于证明 `P`，不把临时引理推导污染到外层上下文；当 `P` 为 `forall <vars> => Q` 时，量化变量及其域前提在 `by` 块内自动进入作用域。
- **递归逻辑函数健全性**：递归 `spec fun` 必须提供合法 `decreases` 以保证终止，防止循环定义引入逻辑矛盾。

## 3. 从程序到结论的正确性要求

以下为目标语义。当前 AST、HIR 事实与 MIR 补证尚未统一。目标要求每条发布性质能从源码声明追到可执行控制流，在指定语义版本、目标配置及显式假设下，对每个合法输入和模型允许的每条执行轨迹成立。仅约束正常返回的后置条件按部分正确性解释，终止、无 panic、可观察效果与清理另列。

1. **固定语义输入**。在类型、名称、所有权和来源解析并降级为 MIR/SSA 后生成强类型 `VcTerm` / `VcProp` / `Obligation`。词项直接绑定 `MirLocal`、字段/索引投影路径与 SSA 版本号，彻底消除字符串拼接与重新解析。控制流直接复用 MIR 的 CFG（覆盖短路、提前返回、`?`、`match` 守卫、循环回边、移动与清理），确保验证的程序与实际执行的程序具有完全一致的求值和失败次序。
2. **生成证明义务**。在实现的条件推导中假设入口前置与实参类型 `invariant`。普通调用先求值一次，再验证实参满足前置条件；外部入口的前提须另有依据。每次写入和可变调用都核对 `writes`，包括随后恢复原值或不返回的路径。每个正常出口（包括 `None` 与 `Err`）分别验证后置条件并重建类型 `invariant`。索引、窄化、除零和可能溢出的算术各自产生独立安全义务，显式记录机器位宽与数学整数之间的转换条件。
3. **更新状态与帧条件**。SSA 版本精确记录赋值与路径合流（Phi 节点只保留所有前驱共同成立的事实）。调用带 `mut` 实参的函数时，若被调者未声明 `writes`，保守失效对应可变位置及其别名依赖；若声明了 `writes`，只保留能证明与写入及其他效果无关的事实，随后按被调者 `ensures` 有条件地恢复结论（例如 `Map.atMut(slot)` 保持 `self.hasSlot(slot)` 与长度不变，同时不误保留被覆盖槽位的旧值）。动态派发按接口声明上界处理。
4. **独立核对覆盖范围**。在应用证明优化之前，由检查路径从有类型的程序重新枚举应有的义务。为不可达分支保存不可达证明，合并或拆分义务时保存对应关系。路径预算用尽、缺失的操作语义、未核验的归纳前提均阻止受影响的结论升级。任何统计都须先说明统计分母。
5. **保留不同维度的结果**。按下表分别记录。一个函数可以在不同性质上得到不同结论。

| 维度 | V6 需要回答的问题 |
| --- | --- |
| 性质与覆盖 | 要求验证什么，哪些站点和路径应有义务，哪些缺失、未建模或未选中 |
| 逻辑判定 | 在列明的假设下已证 `Proved`、证伪 `Refuted` 或未知 `Unknown`。超时和无法解释的模型保留未知 |
| 证据与信任 | 内置规则、独立重放、依赖求解器、外部假设或未兑现的上游承诺。逐项记录来源、依赖及版本 |
| 编译处理 | 实际消除 `Eliminated`、保留检查 `RuntimeChecked`、拒绝 `Rejected`、显式假设 `Assumed`。纯逻辑性质无对应运行时操作时标为不适用 |
| 发布策略 | 选中哪些性质、哪些未知或信任会阻断本次发布、是否允许用于指定优化 |

每条记录还须包含源码范围、声明身份、执行站点、路径前提、规则、目标位宽和配置。入口前提矛盾须单列空真诊断，不能计入有效功能覆盖。正常分支因已证守卫而不可达与整个合法输入域为空应分别报告。

## 4. 跨模块验证、增量缓存与标准库试点

区分三个产物：**公开契约**（进入 `Zeno.api`，规定调用者可以依赖的 `requires`/`ensures`/`writes`/`decreases`/`pub invariant` 与公开 `spec fun`）；**实现摘要**（记录推导的写入、效果与本次验证读取的依赖）；**证明记录**（绑定源快照、目标平台、规范版本、验证器版本与信任清单）。绝不因今天的实现碰巧未写某字段，就未经选择地把它发布为永久公开承诺。

### 三种证据分别复用

| 判断 | 成立条件 | 失效与复用 |
| --- | --- | --- |
| 调用者推导 | 在实参替换下满足前置条件，依照用到的后置、帧、效果、来源与模型推导目标 | 保留所用子句或提供兼容性证明时可复用。仅实现变化无需重求调用者公式 |
| 实现兑现 | 当前实现对全部要求的入口、出口、写入、清理和被调契约给出证据 | 更换实现必须核对新实现的证据。不能仅凭同名声明或同一公开摘要继承 |
| 发布依赖闭合 | 逐条连接到本次选定依赖的实现证据，核对传递信任、目标、策略及实际代码变体 | 依赖替换和信任变化必须重新判级。旧的无条件结论与优化资格立即失效，原条件推导可以保留 |

一个声明可以同时有独立证明的边界性质、依赖外部模型的内容性质和未知的终止性质。上游只提供声明时，允许下游在假设该声明成立的条件下继续推理。缺失兑现证据必须显示为待解决依赖，不能自动补成允许的 `trust`。递归组须联合验证，禁止循环引用同一组未经建立的结论。

**契约演进与接口替换**按调用者原有的合法输入域判断。对齐参数、类型、旧状态和抽象模型后，逐项核对以下条件。

- `old.pre ⇒ new.pre`，原允许的输入仍合法。
- `old.pre ∧ new.post ⇒ old.post`，原输入域上的返回与状态保证继续成立。例如只对正数保证结果为正的函数，扩展到接受零并允许零返回零，可以兼容。
- 在原输入域上 `new.writes ⊆ old.writes`，效果和返回来源不扩大。可由外部构造的状态要继续被接受，公开输出不变式和已有终止保证不能削弱。模型改变须提供可核验的映射。
- 不兼容改动要求版本迁移。无法证明兼容时报告未知，禁止自动认定兼容。新增信任即使保持逻辑兼容也必须单独报告，并按策略阻断。升级版本号不会自动提供证明。

跨包对照沿用 [addLayoutSize 强契约](../../tests/spec/compile-pass/contractComposition.zn) 与 [弱契约](../../tests/spec/compile-fail/contractCompositionWeak.zn)。用源码和仅摘要分别检查同一客户端，隐藏实现时强契约仍可推出目标，弱契约不得靠展开实现补足。验收还须独立检查上游有无兑现证据。

### 标准库与编译器试点

先以 [Slice.binarySearch](../../lib/zeno/core/src/slice.zn) 联通实现、隐藏实现的调用者与发布记录，再扩展以下性质。每个试点都须列出前提、目标、反例与未覆盖范围。

| 试点 | 要求证明的性质 |
| --- | --- |
| [BitSet](../../lib/zeno/alloc/src/bitSet.zn)、`Slice`、`Vec` | 位运算与集合成员一致，`len <= cap`，查找命中与未命中、排序和元素序列保持 |
| `Text` 与 `String` | 切片、拼接和去前缀保持 UTF-8 合法性与字符边界 |
| [Map 与 MapSlot](../../lib/zeno/alloc/src/map.zn) | 键值模型、槽位生命周期、可变借用归还与失效 |
| 布局、`ZMirWire`、`BodyMir` 与网络编解码 | 对齐、大小计算不溢出，合法域上 `decode(encode(x)) == Ok(x)`，错误域上按约定失败 |
| 编译器自身 | `Arena` 索引不越界、MIR 控制流与 DropFlag 结构不变量，按性质核对传递信任 |

## 5. 归纳、反例和可信边界

- 循环须证明初始化、每条回边及 `continue` 的保持，分别检查 `break` 与正常出口。终止还需证明度量有下界并严格下降。现行 `@Total` 服从[效果规范](CONTRACTS.md#2-注解)。在 V6 中放宽至带证明的递归或 `while` 前，必须明确普通构建可独立检查的规则并同步修订规范。
- 有限次展开只支持该界内的结论。SMT 模型要区分可重放的程序反例、契约过弱产生的抽象反例和无法还原的候选。只有核对了相应语义才能证伪相应性质。对可执行输入生成 `example`，在隔离环境核对触发站点、结果及路径。
- 可信计算基础（TCB）包括一旦出错就能使保证失效的规则和实现。独立重放可以移除已覆盖规则对求解器的信任。它不能自行排除错误的源语义、遗漏的义务、错误的编码或后端误编译。差分、双不动点和签名分别提供测试、确定性和来源完整性证据。
- `zeno query context`、LSP 和 AI 可使用诊断与反例提出候选不变式、引理及契约。必须以同一检查路径复核。修复不得暗中收紧输入、削弱承诺、扩大写入、增加信任、删除测试或缩小验证范围。涉及公开语义的修改必须走兼容性审查。

## 6. V1–V4 的交付要求与回归基线

下表记录原始验收要求。现有测试覆盖其中一部分，验收缺口仍然阻断相应保证的发布。

| 批次 | 交付与验证方式 | 阻止发布的反例 |
| --- | --- | --- |
| V1 语法定型与 MIR 验证 IR | 一次性落地后置契约子句、`spec`/`lemma`/`trust assume` 与 `<==>` 解析/类型检查并迁移移除旧注解；废除 AST 字符串双轨，在 MIR/SSA 上构建强类型义务与纯 Zeno 确定性线性/等价类内核 | 删边界、换求值序、调用前清空 `Map`、整数边界溢出或前提矛盾空真仍标已证；不可检查项被静默放行；实参重复求值 |
| V2 帧条件、组合与信任账本 | 实现 `writes` 帧条件、公开摘要进 `Zeno.api`、增量验证缓存与 Trust Ledger；同一客户端分别使用源码和仅摘要的库 | 弱化 `ensures`、加强 `requires`、扩大 `writes`、改变目标字长或新增 `trust` 依赖后仍命中旧证明 |
| V3 归纳、类型不变式与数据抽象 | 点亮类型 `invariant`、循环 `invariant`/`decreases`、`spec fun`/`lemma fun` 与 `SpecSeq`/`SpecSet`/`SpecMap`；在 `BitSet`、`Slice`/`Vec`、`binarySearch`、`Text` 上端到端试点 | 去掉前缀不变式仍声称最早性、删除下降步骤仍声称终止、公开方法破坏类型不变式未报错或递归逻辑函数未检查终止 |
| V4 深度求解与证书生态 | 引入 `zeno verify` 外部 SMT 后端、反例转可执行 `example`、证书重放、账本一致性核对和 `zeno query context` 未证义务导出；并发另建资源协议与原子内存模型后再纳入 | 仅因机器安装求解器就改变 `zeno check`/`build` 结论；超时被误报为反例；未建模的共享写入被顺序规则忽略 |

每批均需固定报告 5 项硬指标：**按性质分类的已证/未知比例、注错反例的误放数（必须为 0）、规格与证明代码行数比、冷验/增量验证耗时、以及实际消除的运行时检查数与发现的真实缺陷数**。出现任何误放或跨目标错用证明即阻断发布，不能用总体证明率抵消。规范版本、目标配置、检查器版本、依赖契约指纹与信任清单均进入证明缓存键。

## 7. V5 和 P0–P2 的现行范围

下表对应仓库的[验证实现](../../compiler/src/verify/)与[集成套件](../../scripts/test_formal_verification.py)。保留原批次名以便定位。通过一组试点不表示支持该理论的全部语义或已满足 §3–5 的发布要求。

| 批次 | 现有入口和能力 | 读结果时需注意 |
| --- | --- | --- |
| V5a | `vcCache` 保存函数级证明记录和 SMT 结果，支持相对源码位置恢复。`smt` 支持进程会话、并行分片和按序归并。LSP 有单文件 CodeLens | 函数键使用整张契约表的摘要，实际失效粒度见 §8。会话复用与后台常驻服务分别衡量 |
| V5b / P1-1 | `mirVcGen` 遍历 AST，利用 HIR 方法表生成义务。`vcMirWp` 对剩余未知后置条件做单公式 WP 补证，另有 MIR 检查消除。`vcPkgSummary` 读写 `.zcs` | 仍有 AST、HIR 和 MIR 多条路径。补证与编译优化各有入口，不能从 WP 命中数推断完整 MIR 覆盖 |
| V5c / P0 | `solver`、`vcTheories`、`smt`、`vcInterface` 涵盖线性算术、位宽与回绕、集合公理、有限展开、数组与位向量编码、接口替换 | 不支持的理论或算术表示能力不足时应保留未知。有限展开不能证明任意深度递归正确 |
| V5d / P1 | 分级门禁、循环不变式候选、私有辅助函数摘要、部分可变借用与切片写区间、Trait 与闭包摘要、量词触发器、诊断建议 | 私有推断不能自动成为公开承诺。建议子句也要验证，修改规格要审查兼容性 |
| P2-1 | 对 `Slice.binarySearch`、`BitSet`、部分 `Vec` 和 `String` 方法运行 Tier 2 过滤试点 | 全包门禁主要检查零证伪和已证数量下限。试点只覆盖生成的义务，不能推出算法功能完备 |
| P2-2 / P2-3 | 默认有界搜索、Tier 2 的 Z3 证书结构检查、部分互斥守卫不变式和挂起点事实失效 | 证书规则尚未完整核验。锁边界检查不能外推至任意弱内存协议、取消与活性 |

## 8. 现行限制与 M0 发布门槛

下列每一项都阻断相关的独立证明或发布保证。M0 是待实施的纠正阶段，不改变当前命令。精确对照输入、判定和故障注入见[架构 §2](FORMAL_VERIFICATION_ARCHITECTURE.md#2-m0-回归与发布阻断条件)。

| 缺口 | 当前影响 | 必须满足的退出条件 |
| --- | --- | --- |
| 帧依赖遗漏 | [摘要](../../compiler/src/verify/vcHirTable.zn)遗漏普通方法的具体写集合，[缓存键](../../compiler/src/verify/vcCache.zn)又依赖整包摘要。扩大写范围可能误用旧证明，无关契约变化也会造成大面积重验 | 冷验、热验和回退判定一致，旧格式失效。M3 再验收精确重验量 |
| 信任依赖不闭合 | [假设记录](../../compiler/src/verify/vcControlFlow.zn)与[上游摘要](../../compiler/src/verify/vcPkgSummary.zn)不能保证每条性质携带完整依赖。即使冷验也可能只使用导入的声明 | 所有输入路径均能追溯传递依赖，缺失、失败、策略不允许分别处理，不能发布为无条件证明 |
| 独立证书语义不完整 | [检查器](../../compiler/src/verify/smtProofCheck.zn)对部分规则只核对结构，Farkas 系数为正不保证能推出矛盾 | 不支持的规则不得计为独立核验。无效证书拒绝，依赖外部求解器的结论清楚标记 |
| 结果发布过早 | [基础检查](../../compiler/src/verify/mirVcGen.zn)先写摘要，[验证驱动](../../compiler/src/verify.zn)再运行 BMC、SMT 和账本处理，[CLI](../../compiler/src/cli/verifyCmd.zn)最后补做 MIR WP | 所有消费者从同一最终结果派生，原样离线回读一致。部分验证不得覆盖全量发布结果 |

## 9. 终局总体架构（V6 目标设计：全栈可验证与 Proof-Carrying 生态）

> **目标设计。** 下文中的等级、语法、包、协议与预算都需经过分期验收。当前行为见 §7–8，工程实现与反例见[配套架构](FORMAL_VERIFICATION_ARCHITECTURE.md)。

### 9.0 终极目标与工程红线

Zeno 的终局目标是成为**全球首个在日常系统编程速度下实现全栈机器可证明正确性（Full-Stack Machine-Checked Soundness）的 AI 原生系统语言（Proof-Carrying Native Systems Language）**。

1. **全栈可证明，无隐蔽信任。** 从安全代码、算法内容、高阶与动态派发、32/64 位可移植性，延伸至 `trust` 底层、内存与硬件、分配器、双向 FFI、MMIO、静态栈界、全局状态、弱内存并发、无锁协议、死锁排除、异步取消与活性、崩溃一致性、IO 轨迹、严格 IEEE-754 与常时间非干涉。底层与并发同样需要机器证明。暂时未消除的假设必须逐条披露。
2. **性能与供应链。** 用已核验证据消除 MIR 检查和死分支，精确发射 LLVM 属性，目标是在典型工作负载上比无契约裸代码更快。签名 `.zpkg` 携带 `.zcs`、求解器无关证书 `ZPF1` 与传递信任账本，支持离线独立复核、零重复求解和契约 SemVer 检查。
3. **全链路可信基础收口。** 让求解器和 AI 退出 TCB。独立的 `packages/verifyKernel` 核验推导并接受自身的严格验证。逐段建立语义保持、义务完整性与翻译正确性证据，辅以参考解释器、差分测试、全局公理可满足性检查、规格变异和可执行反例。目标是端到端保证。
4. **AI 原生证明工程。** `src/` 保存可独立理解的接口，`proofs/` 承载重型引理并按规格访问同包私有状态。AI 可合成、修复和裁剪证明，所有候选须由独立检查路径核验，禁止凭生成来源取得发布资格。

范围不包括通用纯数学研究或逐行验证 LLVM 优化器内部。若以翻译验证替代对某个编译阶段的信任，须覆盖该阶段实际输入输出和声称保持的全部性质。尚未覆盖的后续阶段仍在 TCB 内。

| 工程红线 | 目标及计量 |
| --- | --- |
| 易维护 | 编译器无 SMT 依赖，独立内核零 `trust`，核验核心以少于 3,000 行为预算，不得用遗漏规则、隐藏依赖换取行数。验证引擎单独变动不应重编编译器内核 |
| 极快的日常编译 | 常规构建对 `proofs/` 零遍历、零解析、零求解器启动。含规格的日常检查、构建和测试编译阶段相对等价基线退化 ≤ 2% |
| 极快的验证 | 单函数热编辑 P50 < 150 ms、P95 < 500 ms，内置快路径覆盖 ≥ 80%，冷全量 1→8 核加速 ≥ 5 倍。同一语义环境中泛型主体证明一次。已验命中以零新增求解为结构指标，另测读取、验签、证书核验和端到端耗时 |

低于计时分辨率的延迟仍须报告测量精度。不得把省去求解记为验签耗时 0 ms。所有指标采用[统一测量协议](FORMAL_VERIFICATION_ARCHITECTURE.md#8-性能与确定性验收)。

### 9.1 七层职责

| 层 | 能力 | 必须交给下一层的依据 |
| --- | --- | --- |
| 1 语言与逻辑 | 执行值、可复制规格值与线性规格资源，终止、正性、空类型与擦除规则 | 类型化语义、合法前提、借用归还和全部退出路径 |
| 2 求解 | 多态 MIR、义务切分、依赖裁剪、缓存、快路径、SMT 与并行调度 | 可核验的逐条推导、明确的未知或反例 |
| 3 功能正确性 | 内容视图、可变借用、高阶契约、接口定律与平台条件 | 经过验证的公共承诺和实例化条件 |
| 4 系统性质 | ZMM、底层权限、并发、异步、存储与非干涉 | 各模型的观测边界、环境假设与组合规则 |
| 5 独立核验 | 语义保持、义务覆盖、证书重放、规格质量和后端核对 | 逐段可信基础与每条性质的证据 |
| 6 分发与优化 | 编译包、依赖闭合、MIR 改写与 LLVM 属性 | 绑定实际目标变体、程序点和证据集的产物 |
| 7 使用与演进 | 渐进采纳、契约兼容、LSP Proof State 和 AI 协作 | 可解释的发布结论及需人工决定的契约变更 |

层次描述职责。独立核验从 M0、M1 开始，贯穿所有后续交付。

### 9.2 候选语法与冻结条件

优先复用已有后置子句、上下文关键字和标准库表达，不新增全局保留字。以下为候选设计。冻结依据是实际接口的表达能力、可核验语义和工程成本。新增语义必须遵守[设计护栏](DESIGN_AUDIT.md#演进边界与反复杂度回流护栏)。

1. **零字节规格类型。** 沿用 §2.2 的规格别名和常量，新增类型形式。
   ```ebnf
   specDecl = "spec" (typeAlias | constant | record | enumeration) ;
   // 严格线性权限（move-only + 禁隐式 drop + 禁逃入可循环容器）：pub spec struct PointsTo<T> { ... }
   // 可复制数学模型 / 持久不变式凭证：                            pub spec copy struct GhostInv<I> { ... }
   ```
2. **执行函数的权限传递。** 保留已有接收者语法，只给具名形参与对应实参增加规格形式。
   ```ebnf
   param   = access? "self" | "spec"? access? ident ":" type ;
   callArg = "spec"? ("mut" | "move")? expression ;
   // 例：pub fun ptrWrite<T>(p: CPointer<T>, move v: T, spec mut perm: PointsTo<T>)
   //     ptrWrite(p, move v, spec mut perm)
   ```
   - `spec` 形参与实参完整参与类型检查、借用/线性所有权检查与 VC 生成，在 MIR→LLVM 边界按 0 字节彻底擦除，对 C ABI 与运行期零开销。
   - 返回线性权限直接封装于含 `spec` 字段的返回结构体（如 `struct OwnedPtr<T> { ptr: CPointer<T>, spec perm: PointsTo<T> }`），复用现有 §2.2 `recordMember` 语法。
3. **链式推导。** 仅在证明块内识别上下文关键字 `calc`。
   ```ebnf
   specStmt = ... | "calc" "{" calcStep+ "}" ;
   calcStep = specExpr (";" | ("==" | "<=" | "<" | ">=" | ">" | "==>" | "<==>") specExpr ("by" specBlock)? ) ;
   ```
   - 相邻步骤须共享中间项且关系可传递。降级为逐步核验的 `assert ... by { ... }`，拒绝混用无法组合的方向或关系。
4. **候选注解**
   - **`@Opaque`**（作用于 `spec fun`）：默认对外部隐藏函数体定义，遏制 SMT 展开爆炸；仅在局部证明块内通过 `spec` 内建 `reveal(fnName)` / `reveal(fnName, fuel)` 按需展开。
   - **`@AutoLemma`**（作用于 `lemma fun`）：声明按词项触发器局部自动广播的引理（受模块导入与 `@Opaque` 边界约束），配合触发器循环 lint。

#### 其余能力的候选表达方式

| 能力 | 优先依托现有语法、内建谓词和标准库 |
| --- | --- |
| `mut` 参数 / `-> mut T from ...` / `MutSlice` 预言归还语义 | `spec` 内建谓词 `final(place)`（沿控制流边证明归还关系，见架构 §6） |
| 局部证明块 `spec assert P by { ... }`、`spec let`/`spec var`、`spec { ... }` | 沿用 §2.2，增加作用域与依赖隔离验收 |
| Trait 代数定律与 `@Derive` 自动定理 | 接口 `lemma fun` 和 `@Derive(Eq, Ord, Hash)` 生成定律 `lemma` 的待证义务，不可直接当作公理 |
| 高阶闭包 / `dyn Interface` 契约 | `spec` 内建谓词 `f.requires(args...)` / `f.ensures(args..., ret)` + `dyn Interface` 自动投影 |
| `@Total const fun` 直接入规格 | `const fun` 还须满足纯、无 panic、终止与规格数值语义一致，调用点须证明前置条件 |
| 底层内存 / 未初始化字节 / 分配器 / FFI / MMIO | 标准库线性 `RawMemPerm` / `PointsTo<MaybeUninit<T>>` / `PointsTo<T>` / `SlicePerm<T>` / `MmioReg<T>` + `trust extern` 与 [`@Export` + `@Abi(C)`](FFI.md) |
| 全局 `static`/`Once`/TLS、共享读权限、RC11 原子、无锁与异步活性 | 标准库 `ReadPerm<T>` / `GhostInv<I>` / `AtomicView<T>` / `LockLevel` / `AsyncObligation` |
| 崩溃一致性、IO 轨迹与密码学常时间非干涉 | 标准库 `CrashInvariant` / `IoTrace` 状态机与 `core.secret.Secret<T>` |
| 跨 32/64 位可移植证明、渐进等级、SemVer 兼容与诊断工具 | `--target portable`、`Zeno.toml` 验证等级（L0–L3）、`.zcs` 契约子类型检查、`trigger(expr)`、Proof Profiler / Unsat Core / Spec Mutation / LSP InfoView |

### 9.3 渐进验证与语义约束

- **Level** 选择要求证明的性质。Level 0 覆盖现行语言安全规则，Level 1 增加自动边界、算术、空解引用与声明的无 panic 义务，Level 2 增加内容、帧、类型不变式与约定的终止性质，Level 3 对声明的系统边界要求全栈独立证据与零未消除信任。缺失的性质必须报告，不能通过减少生成量提高等级。
- **Tier** 选择失败策略，现有 `--tier 0|1|2` 行为见 [CLI](CLI_CONTRACT.md#210-zeno-verify)。证据是否独立和传递假设是否为空各自判定。任何 Tier 都不得把未核验声明包装成独立证明。V6 严格发布还必须满足覆盖、证据与依赖闭合门槛。
- **双向调用边界**。调用方须静态证明前置条件，或在允许 panic 且可同义执行时生成检查。被调方的后置条件和写集合也须有证据，无法执行的量词、线性权限与抽象帧不能用空断言替代。没有证据时拒绝依赖该性质，或通过可验证的包装、显式信任边界给出条件保证。检查影响效果，不能让 `@NoPanic` 依赖会失败的回退。
- **按案例冻结**。先用 `Slice.binarySearch` 验证内容与比较器定律，再用 `Vec.atMut`、`MutSlice.splitAt` 和 `Map` 验证权限归还与帧。每项新增构造都须有正反例、作用域与擦除证明、接口差异、失效规则和原生行为核对。引入 `spec destroy` 或防泄漏标记前还须覆盖嵌套容器、析构、取消和逃逸。

### 9.4 M0–M4 分期交付

| 里程碑 | 交付判据 |
| --- | --- |
| M0 现有结论可信 | 关闭 §8 四项缺口。未覆盖的规则明确降级，禁止发布错误肯定结论 |
| M1 最小可信证明体系 | 权威语义、独立义务核对、最小证书子集、发布依赖闭合和稳定包边界贯通一个真实接口 |
| M2 标准库功能正确性 | 查找、排序、容器、文本与编解码内容证明，泛型实例化、借用归还、跨包和双向混合调用验收后逐项冻结语法 |
| M3 规模与优化 | 义务级精确复用、常驻与并发、签名分发、显式证据驱动优化，通过确定性与性能门槛 |
| M4 系统级保证 | 全面扩展底层与硬件、弱内存、异步活性、持久化、浮点、非干涉，完成内核自证、后端翻译验证与端到端可信基础核对 |

每阶段必须保留前序负例，单项未通过就限制对应的发布声明。完整验收矩阵、迁移约束与失败处理见[架构方案](FORMAL_VERIFICATION_ARCHITECTURE.md)。
