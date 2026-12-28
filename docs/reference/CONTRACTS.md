# 注解、效果、契约与 AI 工具协议

本文规定当前语言与工具的行为。完整的形式化验证引擎、统一验证 IR、`zeno verify`、SMT 后端与验证账本见[形式化验证](FORMAL_VERIFICATION.md)；AI 任务理解、API 发现与验收协议见 [AI 友好度](AI_UNDERSTANDING.md)。

## 1. 效果：推导事实，明示承诺

```zeno
/// 读取前两字节，短输入交给调用者处理。
@Pure @NoAlloc @NoPanic
pub fun version(data: Bytes) -> Option<U16> {
    if data.len() < 2 {
        return None
    }
    return Some(data.readU16Le(0))
}
```

效果分为 `Alloc`（动态分配、隐式装箱、容量增长）、`IO`（访问外部世界）、`Block`（可能阻塞的系统调用、等待、锁竞争、同步收尾）、`Sync`（同步与调度）、`State`（读写可变全局状态或经只读访问修改内部状态）和 `Panic`（可达 panic，含算术与边界检查、契约失败及走 panic 策略的 OOM）。外部写入与非确定性另作证据保留。

- **普通函数的效果总是推导**，以直接调用边上的集合并集为起点，递归组迭代到不动点。析构、隐式清理、回调和契约检查计入。禁止通过函数名猜测行为，未注解也不表示无效果。
- **泛型函数的效果是透明的**：它等于函数自身的效果并上实际调用到的约束方法、闭包和类型参数操作的效果，在实例化处结算。`mapCopy<F: Fn<fun(T) -> U>>` 的效果因此取决于传入的闭包。需要与实参无关的保证时，在约束上写效果约束，如 `F: Fn<fun(T) -> U> + NoAlloc`，调用方传入的闭包必须满足它。
- **接口方法、`dyn` 调用和函数类型采用封闭世界**：未写注解的接口方法不允许 `Alloc`、`IO`、`Block`、`Sync`、`State`，允许 `Panic`。需要更多效果时写 `@May(IO, Alloc)`，写 `@NoPanic` 进一步禁止 panic。实现不能超出接口允许的效果。`dyn` 调用按接口声明的上界计算。
- **外部函数**没有 `@May` 时效果未知，未知不能满足任何硬约束。`@May(...)` 是 `trust` 下的人工承诺。

硬约束注解只表示禁止。函数上的 `@Pure`、`@NoAlloc`、`@NoBlock`、`@NoPanic` 检查推导结果是否满足，不满足时报告破坏约束的调用链。

## 2. 注解

注解置于声明上方，紧随 `///` 声明文档注释（`//!` 模块文档注释置于文件顶部），可一行一个或同行并列。名字区分大小写。未知、重复、目标不符或互相冲突的注解是错误。默认不发射运行时反射数据。返回来源写在签名的 `from` 中，编译期可调用性用 `const fun` 声明，二者都不是注解。

| 注解 | 含义和检查 |
| --- | --- |
| `@Pure` | 无外部可观察副作用，结果只依赖输入。禁止修改调用者存储、`IO`、`State`、`Sync`、依赖时间或随机性。内部临时分配和失败可能性单独检查 |
| `@NoAlloc` | 禁止 `Alloc`。预留容量证明只能消除已覆盖的分配路径 |
| `@NoBlock` | 禁止 `Block` |
| `@NoPanic` | 禁止 `Panic`，未经事实系统证明的检查都算可达 panic |
| `@Total` | 保证终止：调用图无递归，只有遍历有限范围或容器的 `for` 循环，只调用 `@Total` 函数 |
| `@May(...)` | 用于接口方法和外部函数，声明允许的效果上界 |
| `@Requires(expr)` | 调用者满足的前置条件 |
| `@Ensures(expr)` | 实现对每个正常返回值的承诺，`result` 代表返回值 |
| `@Derive(...)` | 由编译器生成 `Eq`、`Ord`、`Hash`、`Clone`、`Debug` 中列出的实现 |
| `@Inline`、`@Cold` | 优化提示，不能改变类型、效果、失败或清理行为 |
| `@Layout`、`@Export`、`@Abi` | 布局或外部调用约定，见 [FFI](FFI.md) |
| `@Deprecated("理由")` | 对使用方发出可定位的弃用提示 |
| `@Os(Darwin, Linux, Windows)` / `@!Os(...)` | 目标平台条件过滤，支持三种位置：文件顶部 `@!Os(...)`（整模块按目标平台裁剪，非匹配平台跳过该模块的 `use`、声明与代码生成，且其他模块导入已裁剪模块时报错）、`use` 声明上的 `@Os(...)`（在导入解析与环检测前按目标平台过滤）、以及顶层声明与 `example` 上的 `@Os(...)`；运行期零分发开销；文件级或 `use` 上使用非 `Os` 注解、非法平台名、空参数、重复注解或用于成员时报 `E0310` |

接口实现不得要求更强前置条件，不能减弱返回保证、扩大来源或增加接口禁止的效果。无法证明蕴含时要求等价的规范化条件。

## 3. 行为契约与形式化规格

函数与方法优先使用签名后的裸契约子句（`requires`、`writes`、`decreases`、`ensures`），并支持结构体/枚举 `[pub] invariant`、0 字节 `spec` 幽灵字段、`while`/`for`/`loop` 上的 `invariant`/`decreases`、`spec fun`/`lemma fun`/`spec type`/`spec const`、零运行时 `spec let`/`spec var`/`spec assert [by { ... }]`/`spec { ... }` 与 `trust assume`（详见[形式化验证](FORMAL_VERIFICATION.md)）。历史 `@Requires` / `@Ensures` 注解在自举迁移期内仍与后置子句降级至同一统一表示，可用 `zeno check <path> --fix --migrate-contracts` 自动批量迁移。

`requires`、`ensures` 与不变式是可终止、无副作用的布尔表达式，允许常量、已初始化参数、只读字段、比较、范围、布尔组合、`old(expr)`、`result`、逻辑双蕴含 `<==>`、受限量词 `forall`/`exists` 与模式判断，以及：

- 调用同时标有 `@Pure`、`@NoPanic` 和 `@Total` 的函数和方法，如 `self.len()`、`text.isCharBoundary(n)`；
- 蕴含 `a ==> b`，优先级最低且右结合；
- `@Ensures` 中的 `old(expr)`，表示进入函数时 `expr` 的值，用于为 `mut` 参数写后置条件；
- 模式判断 `result is Some(value)` / `result is Ok(value)`，绑定的名字在同一蕴含的右侧可用；布尔结果条件可写 `result ==> ...`、`!result ==> ...` 或无前置分段 `true ==> ...`。标准库常以 `result is Ok(written) ==> ...` 等形式表达成功保证。

契约中的整数运算按数学整数计算，不会溢出。禁止分配、IO、移动、隐式 panic、量词和其他函数调用。后置条件可读取返回值与仍有效参数，不能读取已转移资源。

```zeno
@Requires(index + 2 <= self.len())
pub fun readU16Le(self, index: USize) -> U16

@Ensures(result ==> prefix.len() <= self.len() && self.isCharBoundary(prefix.len()))
pub fun startsWith(self, prefix: Text) -> Bool

@Ensures(self.len() == old(self.len()) + 1)
pub fun push(mut self, move value: T)
```

1. 实参从左到右求值一次。检查前置条件后进入函数。不会为检查重复调用实参表达式。
2. 能按第 4 节证明成立的检查消除，确定违反的调用或返回给出静态诊断。其余检查在执行路径保留，失败进入契约 panic。Dev 与 Release 的安全性一致。
3. 正常返回包括由 `?` 生成的 `Err` 和 `None`。形成返回值后、正常交付前验证后置条件，清理规则与普通返回相同。
4. `@NoPanic` 下必须证明相应检查不会失败。未经证明或未经实际检查的条件不得用于去掉安全检查或生成后端假设。

## 4. 事实系统

程序是否被接受（`@NoPanic`、`@Requires` 的静态证明、越界与溢出检查的消除对 `@NoPanic` 的影响）只取决于本节规定的事实，所有合格实现必须推出完全相同的结论。实现可以推出更多事实，但只能用于优化，不能让本应拒绝的程序通过，也不能让本应通过的程序失败。

1. **原子事实**：整数变量、常量、无副作用的 `len()` 调用以及 `@Pure @NoPanic @Total` 调用之间的线性比较 `< <= > >= == !=`，允许加减常量和加减其他原子项，如 `index + 2 <= data.len()`。纯函数调用按被调者与实参的语法相等视为同一项，作为不解释的谓词或整数项。
2. **分支细化**：`if`、`while` 和 `&&` 左侧条件在为真的分支中成立，为假时其否定成立。`return`、`break`、`continue` 和 `Never` 调用之后，导致提前退出的条件的否定在后续代码中成立。`is` 和 `?` 的成功分支得到相应的模式事实。
3. **循环**：`for i in a..b` 在循环体内给出 `a <= i` 与 `i < b`，`..=` 给出 `i <= b`。其他循环只保留循环中未被修改的项的事实。
4. **调用**：被调者的 `@Ensures` 在调用后成为事实，`@Requires` 须由当前事实蕴含才算静态证明。
5. **失效**：对一个位置的赋值或 `mut` 访问使所有提及该位置或依赖其 `len()`/`hasSlot(...)` 的事实失效；函数入口的 `@Requires` 事实（含 `hasSlot` 槽位事实）先进入当前路径假设，并随后续变异一起失效。调用携带 `mut`/`move` 实参（或 `mut` 接收者方法调用）时，在调用点使被修改位置及其别名依赖的事实失效，随后立即按实参和返回值实例化被调者 `@Ensures`，对前提在调用前已成立的条件把结论作为派生事实恢复不变式（例如 `Map.atMut(slot)` 仅改写槽位内元素值，其 `@Ensures` 保持 `self.hasSlot(slot)` 与 `self.len() == old(self.len())` 成立）。契约路径分析同步维护变量别名版本：赋值更新别名并失效提及旧值的事实；`if` 分支分别分析后只合并两边共同的事实、规则与相同别名，分支不一致的别名不再折叠初值或旧值；循环体按赋值、`mut` 访问与 `mut` 调用使被修改位置及其别名依赖的事实、规则和别名失效，循环后只保留未被修改项的事实。
6. 跨函数推理只通过声明摘要中的契约进行，不展开被调函数体：调用点把被调者 `@Ensures` 的蕴含前提与结论按实参和返回值实例化，前提被当前事实蕴含时把结论加入调用方事实；整数常量按模块作用域可见绑定与声明身份解析字面值折叠（含通过 `use` 导入的常量，同时排除形参遮蔽）。普通表达式检查复用同一线性边界引擎：`@NoPanic` 下的索引访问若被当前分支条件、范围循环边界或函数 `@Requires` 蕴含上下界，则不再计入 Panic 效果；`@NoPanic` 调用带 `@Requires` 的自由函数或方法时必须证明前置条件，否则报告 `E0309`；任何调用者能静态证伪前置条件时也报告 `E0309`；未证明且非 `@NoPanic` 的调用保留运行时检查并给调用者加入可能的 `Panic` 效果，随调用图传播，间接调用链中的 `@NoPanic` 同样须证明；若前置条件表达式无法构造成运行时检查且未获静态证明，报告 `E0309`，不得静默跳过检查。`context` 候选过滤与正式检查共享同一事实/契约判定：分支内由布尔调用后置条件（如 `startsWith` 蕴含长度和字符边界事实）及线性条件得到的事实也用于证明候选的 `@Requires`。调用规则实例化按绑定身份同时替换形参与常量，避免交换实参、改名形参或同名常量/参数遮蔽造成错误推导；常量表达式与局部别名在返回路径先折叠/追踪到具体构造（如 `Some(x)`）再匹配模式后置条件。不做非线性乘除推理、量词推理和堆形状推理，契约之外的调用结果没有事实。判定使用常量比较、线性项规范化与整数上下界推理。
7. 可组合保证随声明摘要保存并在隐藏函数体（模块摘要/包产物复用）时继续生效。例如 `addLayoutSize` 的完整契约规定超过 `maxObjectBytes` 时返回 `invalidObjectSize`（上限加一），调用方据此只凭契约与常量即可证明对 `invalidObjectSize` 再累加任意非负尺寸仍返回该标记；若契约削弱为仅保证结果不超过标记，调用方缺失的保证必须报告为 `E0309`，不能静默通过。

## 5. 组合注解

```zeno
annotation Realtime {
    @NoAlloc
    @NoBlock
    @NoPanic
}

@Realtime
pub fun silence(mut samples: MutSlice<F32>) {
    for mut sample in mut samples {
        sample = 0.0
    }
}
```

组合注解是硬约束的有限集合。展开后按目标声明检查，循环展开或冲突报错。只允许硬约束和其他合法组合。不得执行生成器、读取文件、注册对象或改变语法。摘要包含规范化展开结果。优化提示和 ABI 属性不能打包成隐含行为。

## 6. 可执行意图与未完成代码

```zeno
@Pure @NoAlloc @NoPanic
pub fun firstWord(data: Bytes) -> Option<U16> {
    if data.len() < 2 {
        return None
    }
    let word: U16 = hole(word)
    return Some(word)
}

example firstWord {
    expect firstWord([1, 2].view()) == Some(513)
    expect firstWord([1].view()) == None
}
```

- `example name` 绑定同文件函数，按测试运行。块内可以写 `let`、`var` 和调用等普通语句，`expect expr` 行的表达式必须为 Bool，失败诊断指向具体行。示例不参与生产链接，不作为优化事实。
- `hole` 是匿名表达式占位，`hole(name)` 在函数内唯一。无法唯一确定期望类型时报告未解约束，不生成虚构的具体类型。
- 草稿检查可继续验证其他函数，并返回 `incomplete`。依赖占位符的分支不得产生已证明的所有权、效果、CTFE 或范围事实。草稿不进入已验证缓存。常规检查、测试、构建和发布在选中模块含占位符时都要失败，即使占位符位于不可达代码。
- 上下文来自当前快照。过滤不可见、已移动、借用冲突或无法满足已知约束的候选。候选不承诺满足全部行为示例。

`zeno context src/protocol.zn --hole word --json` 的响应示意如下（节选）。

```json
{
  "schemaVersion": 1,
  "tool": "zeno-context",
  "queryStatus": "ok",
  "sourceStatus": "incomplete",
  "snapshotId": "<256-bit hex>",
  "symbol": "app.protocol.firstWord",
  "target": {"file": "src/protocol.zn", "startByte": 126, "endByte": 136, "kind": "hole", "hole": "word"},
  "expected": "U16",
  "expectedReason": null,
  "actual": null,
  "available": [{"name": "data", "type": "Bytes", "access": "read", "reason": "", "readable": true, "writable": false, "movable": false, "fields": []}],
  "facts": [{"kind": "condition", "text": "data.len() >= 2", "subject": "data", "reason": "branch", "source": {"file": "src/protocol.zn", "startByte": 52, "endByte": 66}}],
  "lostFacts": [],
  "constraints": ["Pure", "NoAlloc", "NoPanic"],
  "effects": ["Pure", "NoAlloc", "NoPanic"],
  "derivedEffects": [],
  "returnSources": [],
  "evidence": {"expected": "compiler-proven", "available": "compiler-proven", "facts": "compiler-proven", "examples": "not-run"},
  "examples": [{"name": "firstWord", "module": "app.protocol", "symbol": "app.protocol.firstWord", "file": "src/protocol.zn", "startByte": 142, "endByte": 214}],
  "candidates": ["data.readU16Be(0)", "data.readU16Le(0)"],
  "alternatives": [
    {"expression": "data.readU16Be(0)", "status": "pending", "source": "", "requires": ["data.len() >= 2"], "effects": ["Pure", "NoAlloc", "NoPanic", "Total"], "imports": [], "calls": ["core.slice.Slice.readU16Be(self: Bytes, index: USize) -> U16"]}
  ],
  "coverage": {"core": "complete", "search": "bounded"}
}
```

- `queryStatus` 描述查询执行结果：`ok`、`ambiguous`、`noExpression`、`noTarget` 或 `error`；`sourceStatus` 描述源程序：`complete`、`incomplete`（存在合法 `hole` 草稿）或 `invalid`（其他错误）。正常 `check`/`build`/`test` 不放宽，仍对 `hole` 报 E0311。
- `expected`/`actual` 区分上下文的唯一要求与原表达式实际类型；没有唯一上下文时 `expected` 为 `null`，并在 `expectedReason`/`unknowns` 说明原因。`--at <file>:<byte>` 选择包含该 UTF-8 字节的最内层表达式；没有表达式包含该字节时返回 `noExpression`。
- `facts` 只包含当前查询位置确实成立的事实（分支条件与 `hasSlot` 槽位事实），每条带 `kind`、来源规则与源码位置；`move`、赋值或 `mut` 访问按绑定身份与字段路径使相关事实失效，失效记录进入 `lostFacts` 并保留建立位置、失效位置与原因，早退分支的否定在后续位置成立，变量遮蔽不会继承外层同名事实。`available` 区分读、写、消费和字段并给出权限原因，移动后、活跃借用冲突或不可见的名字与字段不列为可用。同一操作的权限判断与 `hasSlot` 前置条件由正式检查器和查询共享同一实现，诊断以 labels/notes 指向借用参数声明、视图声明、槽位事实的建立点与失效点。
- `constraints` 聚合显式效果承诺与契约标注，`effects` 单独报告显式效果承诺，`derivedEffects` 报告推导效果，`returnSources` 报告返回来源约束。候选由期望类型、返回来源约束、可用值的权限与当前事实按正式类型合一和前置条件检查搜索得到：只接受权限允许、前置条件被当前事实蕴含、返回来源符合 `from` 且不违反调用方硬约束的调用链；不依赖特定方法名。`alternatives` 为每个候选附 `status`（待检查）、来源、所依赖事实、累计效果、导入与已用声明签名；`candidates` 是同一结果的表达式列表，均非穷尽且不声称通过行为示例。`examples` 按解析后的 `defId` 反向调用图线性裁剪，只保留直接或经调用边到达目标（含其泛型单态实例）的示例；`behavior` 收集顶层及嵌套控制流中的 `expect` 与 `std.test` 断言，并按目标函数、接收者与匹配绑定反向裁剪 `setup` 行，去掉无关断言及其构造依赖；`--function` 同时解析自由函数与 `Type.method` 方法名（保留真实泛型参数名，对带 `tests/**` 的 `freestanding` 包按 hosted profile 检查测试包），并纳入包级 `tests/**` 黑盒示例：先按完整限定名与限定后缀匹配，简单名优先查询包根内函数（方法同名时保留既有解析顺序）；多个同名自由函数或无法消除歧义时返回 `queryStatus: ambiguous` 与匹配列表；无直接调用边到达方法时保守回退到包级示例并在 `unknowns` 说明；`coverage` 标记核心上下文与搜索是否被预算截断；`evidence` 区分编译器已证明、示例实测和未运行。
- 未保存草稿通过只读覆盖层 `--overlay <project-relative-path>=<draft-file>` 生效，优先于磁盘内容；查询以只读方式复用摘要/查询缓存及上游包产物，草稿检查不发布摘要缓存、不更新 `Zeno.api` 或已验证构建记录。`snapshotId` 覆盖影响语义的清单、目标、编译器版本、配置、生产源码哈希、`tests/**` 文件树与 `Zeno.api` 内容（含预检内存覆盖层），不含工作区绝对路径。

补丁预检 `zeno preview <pkg> --edits edits.json --json` 使用同一快照模型：`edits.json` 含 `baseSnapshotId` 与 `edits`（工作区相对路径、原文件半开 UTF-8 字节区间、`replacement`）。拒绝过期基线、越界、无效 UTF-8 边界和重叠编辑，全部校验通过才一次性生成隔离候选，以只读方式复用摘要缓存与未受覆盖的上游包产物，不覆写源文件、`Zeno.api` 或正式缓存。输出分列 `apiChanges`、`affected`（附调用原因与文件位置）、`checks`、`tests`、`behavior`、`unknowns` 与 `diagnostics`；只报告当前快照可见的调用方。`behavior` 独立比较基线与候选的示例断言（含嵌套控制流内的 `expect` 与 `std.test` 断言）与输入构造（`setupChanges`）及示例依赖函数（`dependencyChanges`）；依赖按真实解析调用图跨模块收集，包含断言内部嵌套调用产生的辅助函数，但不把直接断言目标函数当作依赖；删除断言、改写期望、缩小输入域、修改示例调用的辅助函数或删除示例都使保护失败并可见；受保护执行同时恢复基线示例块及其基线依赖函数源码（包括跨模块依赖所在模块）；默认不运行项目代码，未运行断言标 `not_run`；`--run-affected` 在隔离临时工作区通过单次 `zeno test --report-json` 复用单一测试 harness 运行受影响示例，并使用恢复基线示例后的源码，候选改写验收条件不能掩盖回归。失败按 `failureKind` 区分业务差异（`behavior`，含 `expect failed` 与 `assertion failed`）与安全失败（`safety`），并附反例断言、`detail` 与可重放的 `replay` 过滤命令；静态安全/契约诊断列入 `staticFailures`。`contractCompatibility` 对公开声明做语义比较：旧 `@Requires` 必须蕴含新前置（否则 `requires_strengthened` 阻断），新 `@Ensures` 必须蕴含旧后置（否则 `ensures_weakened` 阻断）；兼容的削弱前置或加强后置仅可见不阻断。`--run-affected` 还对变更的 `@Pure`、无契约、原生/Text 基本参数（至多 2 个）且无同模块辅助依赖的函数生成确定性边界输入，在隔离工作区将基线函数副本与候选并排执行，把区分输入、两侧结果与 `value_changed`/`candidate_panic` 分类写入 `behavior.differential`，并明确列出输入域与“相等不构成等价证明”的边界；发现差异使 `checks.differential.ok=false` 与预检失败；行为失败通过运行时 `expect failed at line N` 定位到具体基线断言并附 `failedLine`；示例中同一接收者重复 `.clone()` 时在 `evidenceLimits` 提示该证据无法区分返回句柄身份与互换句柄。公开摘要与 `Zeno.api` 不一致标记为 `E0312` 失败项，不自动更新摘要使其通过。

两个端序都满足类型、长度与 `readU16Le` 的前置条件，第一条示例负责区分它们。填入 `data.readU16Le(0)` 后，重新检查整个函数及受影响的调用者，并运行对应示例。

## 7. 公开 API 摘要

每个包在根目录提交 `Zeno.api`，记录所有 `pub` 声明的规范化签名、返回来源、推导出的效果、契约、布局与 ABI。`zeno api --update` 重新生成该文件。`zeno check` 发现公开摘要与 `Zeno.api` 不一致时报告 E0312，列出变化项与原因，直到开发者更新文件。这样推导出的效果对使用者和代码评审都是可见的，修改函数体导致的公开效果变化不会悄悄发布。`pkg` 摘要只用于增量编译，不进入该文件。

## 8. 工具边界

| 目标命令 | 必须返回的内容 |
| --- | --- |
| `zeno context <symbol>` | 签名、文档、示例、直接使用的可见声明与约束，默认不展开依赖函数体 |
| `zeno context <path> --hole <name> \| --at <file>:<byte>` | 目标位置的范围与符号、期望/实际类型、可用变量及访问方式、带来源的事实、显式与推导效果、约束、示例引用、候选与未知项；草稿通过只读覆盖层隔离 |
| `zeno preview <pkg> --edits <edits.json> [--run-affected]` | 基线/候选快照、公开契约差异、可见受影响调用方及原因、检查与公开摘要结果、建议及实测示例；不修改工作区、不发布缓存 |
| `zeno inspect <symbol>` | 区分显式承诺、推导效果、未知效果及调用证据，给出返回来源与派发方式 |
| `zeno check` | 默认启用快照与查询增量复用，输出受影响闭包及诊断，缺少基线时执行完整检查 |
| `zeno explain <code>` | 规则、错误原因与修复方向。具体错误实例还应附带发生和失效位置 |
| `zeno api --update` | 重新生成 `Zeno.api` 并列出与上一版的差异 |
| `zeno diff <pkg> --against <base>` | 对比两个快照的接口、访问、来源、前后置条件、ABI 与效果变化，列出受影响调用者 |
| `zeno test --filter <pat>` | 按子串或 `--exact` 显式指定测试范围 |

机器输出带版本。位置用文件内 UTF-8 半开字节区间，行列从 1 开始。修改建议绑定源文件指纹，过期时拒绝自动应用。诊断按包、文件、偏移和错误码稳定排序，缓存命中必须重放。工具离线可用，无模型调用或跨工程索引要求。
