# Zeno 语义查询与补丁预检：实现与验收提案

本文保留语义查询与补丁预检的原始提案。当前目标见 [AI 友好度总体设计](docs/AI_UNDERSTANDING.md)，查询和审查分别见[最小上下文](docs/ai/CONTEXT.md)与[补丁验收](docs/ai/REVIEW.md)。已发布的命令和字段见 [CLI 契约](docs/CLI_CONTRACT.md)。

## 1. 用户最终能做什么

| 用户的问题 | 提议的入口 | 应交付的答案 |
| --- | --- | --- |
| 这里缺的表达式必须满足什么？ | `zeno context tests/spec/compile-fail/hole.zn --hole word --json` | 该处的期望类型、可用变量及访问方式、有效事实、效果和来源约束，以及有关示例的位置 |
| 已有表达式换成别的写法要满足什么？ | `zeno context compiler --at src/resolve/fileSummary.zn:<byte> --json` | 表达式范围、上下文期望、原表达式的实际类型。无需修改源码插入 hole |
| 这组修改会影响谁？ | `zeno preview compiler --edits edits.json --json` | 指定基线与候选版本间的公开契约差异、调用方及原因、检查结果和建议测试 |
| 改完后的行为验证过吗？ | 同一预检加 `--run-affected` | 在候选快照执行受影响示例，返回通过、失败或未运行及原因。默认预检不运行项目代码 |

示例：目标是从两个字节取得 U16。查询可说明早退后长度至少为 2；如果大小端读法都满足静态条件，两者都可列为候选。已有示例若要求输入 [1, 2] 得到 513，可以区分两者。只发现该示例时返回它的引用；只有在具体候选上真实执行通过，才能报告这个候选通过了示例。没有端序要求时保留未知，不替用户选定。

## 2. 对外协议

- **同一输入。** 请求包含工程根、目标与配置、查询位置以及可选的未保存文件内容。命令行按包路径或显式的隔离单文件语义加载；编辑器必须携带所属工程，不能把包内文件默认为隔离模块。生成稳定的 snapshotId，覆盖影响语义的源码、清单、锁、目标、编译器版本及配置。未保存缓冲区和多文件编辑在只读覆盖层生效。
- **定位。** 源码范围用 UTF-8 字节半开区间；编辑器在边界转换 UTF-16 等客户端坐标。光标选包含该字节的最内层表达式；空白处无匹配就返回 noExpression。支持显式范围选择外层表达式。hole 名在文件中匹配多处时返回符号及范围供消歧，不默认选第一处。
- **查询结果。** 版本化 JSON 包含 snapshotId、位置、所属符号、expected、actual、available、facts、constraints、examples、unknowns 和 diagnostics。区分“外层要求 U16”与“旧实现恰好得到 U16”；上下文没有唯一期望时，expected 为 null 并说明原因。事实带来源位置，可用性区分读、写、消费和字段，不能用一个布尔值代替。候选列表非穷尽；候选只有经正常规则复查才标为静态可用。
- **补丁输入。** edits.json 含 baseSnapshotId 和 edits，每项为工作区内相对路径、原文件的 [startByte,endByte) 和 replacement。所有范围均相对同一原始版本；拒绝重叠编辑、越界、无效 UTF-8 边界或过期基线。校验全通过才一次性生成候选版本。预检不覆写源文件、Zeno.api 或已验证构建记录。
- **预检结果。** 分开列出 apiChanges、affected（附原因及覆盖的工作区）、checks、tests 和 unknowns。只报告本快照可见的调用方，公开 API 可能有未知外部消费者。源码含错时保留对应诊断，把无法可靠计算的差异标为未知。不能将“没有算出差异”返回为“没有差异”。
- **状态。** queryStatus 表示查询执行情况，sourceStatus 表示源程序 complete / incomplete / invalid；证据区分编译器已证明、示例实测、未知。对合法草稿成功取得上下文，查询本身返回 0；目标不存在、过期或候选预检失败返回 1，参数用法错误返回 2，内部错误返回 3。在预检中另标失败项，例如公开摘要不一致 E0312；不自动更新摘要使预检通过。正常 check / build / test 不放宽。

## 3. 改动地图

| 落点（仓库相对路径） | 现有能力与需要补的实现 |
| --- | --- |
| `compiler/src/main.zn`、`cli/options.zn`（后者相对 compiler/src）；新增同目录下 `cli/contextCmd.zn`、`cli/previewCmd.zn` | 新命令只负责解析请求、编码结果与退出码。把结构化请求/结果留在会话层，编辑器通过同一接口消费，不从人读诊断中提取类型。 |
| `compiler/src/session/snapshot.zn`、`resolve/loader.zn`、`session/run.zn`（后两项相对 compiler/src） | 现有 loadProjectRequest 提供包图、清单及单文件入口，不等于完整的源码覆盖层。让源码加载、位置映射、缓存键与后续预检测试读取同一冻结输入。实现基线/候选隔离。现有 includeExamples 随 test 开启；给查询增加只读示例索引，不隐式执行示例。 |
| `compiler/src/ast.zn`、`parse/expr.zn`、`diag.zn` | 复用已有 HoleExpr、表达式范围和 FileTable；按文件与范围找到目标 AST。把结果用快照、稳定符号及源码范围标识，不向客户端暴露 Arena 下标。无需新增关键字。 |
| `compiler/src/sema/expr.zn`、`state.zn`、`locals.zn`、`ownership.zn`、`borrow.zn`（后三项及 state 均为同一 sema 目录） | lowerHoleExpr 目前直接报 IncompleteExpression。增加仅查询请求使用的收集器。在目标表达式求值前记录期望类型、作用域与可用 place；求值后单独记录已有表达式的实际类型。按 move、活动借用和可见性判断各类访问。草稿中的 hole 保持未知，不用零值或假 HIR 常量继续证明程序。 |
| `compiler/src/sema/contracts.zn`、`contractFacts.zn`、`effects.zn`、`provenance.zn` | 合同事实和效果不全在 lowerHoleExpr 时就绪：分别在对应分析阶段按同一查询点收集，再在会话层汇合。复用正常检查的分支合并、早退与 mut 失效规则；没有证据时返回未知。显式效果承诺与推导效果分字段报告，返回来源约束独立报告。 |
| `compiler/src/sema/finalize.zn`、`session/run.zn`、`driver/depIndex.zn` | 复用 example 登记与运行入口，返回符号、位置和关联理由。直接绑定的示例与通过调用边找到的测试分列。缺少测试依赖边时扩大到整包或工作区，并明确原因。 |
| `compiler/src/sema/canonicalSummary.zn`、`driver/queryEngine.zn`、`driver/depIndex.zn`、`cli/checkState.zn` | 比较基线/候选的规范化接口、效果、契约、来源和 ABI；沿反向依赖取受影响闭包。区分“需重检”“已检查且通过”“确实出现诊断”。私有实现也可能改变行为；公开摘要相同不能据此跳过行为测试。候选缓存使用隔离命名空间，可回收，不污染正式构建。 |
| `docs/CONTRACTS.md`、`docs/CLI_CONTRACT.md`、`docs/COMPILATION.md`、`examples/`、`tests/spec/`、`scripts/run_spec_tests.py` | 分别冻结证据语义、命令协议、快照和缓存边界；补一个可读示例和两类夹具 context-query、patch-preview。接入测试驱动和自举比较，不改 LLVM、运行时 ABI 或生产语言语义。 |

表内简写路径与该行首文件同属 compiler/src，sema 文件在 sema 子目录。建议实现边界依次为：位置查询及草稿隔离；完整表达式、候选和示例证据；双快照影响分析及编辑器接入。每个边界均有独立黑盒验收，最终通过同一协议组合。

## 4. 怎么验证

| 夹具／对照 | 通过条件 |
| --- | --- |
| 已有 tests/spec/compile-fail/hole.zn | 正常 check 仍按原行报 E0311；context 成功返回 incomplete、U16、可读 data 和早退后的长度事实。草稿不得发布已验证缓存。 |
| 把观察点移到 guard 之前；或在 guard 后加入可能改变相关长度的 mut 操作 | 长度事实随位置改变而消失，除非调用的后置条件恢复它。没有写明端序时不得标为已证明。 |
| 移动整个值、只移动字段、活跃独占借用、同名变量遮蔽 | 输出与正常检查一致：消费过的字段不可读，未受影响字段保留相应访问；不可借用的操作不列为可用；变量来自正确的声明。 |
| 对同一处使用命名 hole、源范围、编辑器光标定位；加入中文和嵌套表达式 | 等价目标得到相同的外部约束；完整表达式另有 actual。错误字节位置、同名 hole、无匹配目标有明确结果。编辑器改动优先于磁盘旧内容。 |
| 大小端两个静态可用的候选；示例指定 [1,2] → 513 | 查询先返回候选和示例引用，tests 为未运行；单独预检运行两个候选后只有小端通过该示例。删除示例后不能声称二者行为等价。 |
| 修改私有函数体但保持接口不变；另案改变公开效果、from 或前置条件 | 前者无公开差异但相关行为测试仍入选；后者报告具体差异和重检原因。用完整冷检查和全量测试作参照，夹具中故意制造的失败均被预检捕获。 |
| 跨包调用、多文件编辑、递归调用组、缺测试索引 | 覆盖可见的传递调用方并稳定去重；无足够索引时扩大检查/测试；不承诺覆盖外部依赖方。 |
| 查询后更改源码再提交旧补丁，或补丁包含重叠区间 | 拒绝过期或无效的一整组编辑；源码、公开摘要、正式缓存与二进制不变。隔离候选失败后对原工程重新 check，结果与预检前一致。 |
| 冷缓存、热缓存、不同工作区绝对路径；zeno2 和 zeno3 | 同一规范化输入返回相同 JSON 字节，结果无临时路径、时钟或遍历次序。完整双不动点、原规格及包测试保持通过。 |

规格驱动接入新分类后，执行：

```sh
scripts/dev_verify.sh
python3 scripts/run_spec_tests.py --compiler out/dev/zeno --category context-query
python3 scripts/run_spec_tests.py --compiler out/dev/zeno --category patch-preview
scripts/verify_bootstrap.sh
```

**验证“对 AI 有帮助”单独做。** 留出三个任务族：有/无字节序示例、移动/借用后的替换、修改公开效果后的跨包修复。固定模型、初始源码、任务说明、调用预算和独立隐藏用例；分别只提供现有命令或增加新协议。对照首次通过隐藏用例的比例、修复轮数、漏掉的受影响调用方，以及信息不足时是否明确指出缺少哪项要求。报告样本数、失败实例和查询延迟，不把候选数量、生成文本长度或一个绿色测试当成收益。上述命令和指标是未来验收要求，本设计稿没有执行它们。
