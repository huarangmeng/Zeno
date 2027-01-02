# AI 友好度评判标准与评测体系

本文档定义 Zeno 评判一项面向 AI（及人类开发者）的语言、标准库、诊断或 CLI 改动**是否真正有价值**的客观准则，以及配套的双层可复用评测体系。

核心设计原则：**对外接口极简、复杂逻辑内敛、一切结论以反事实盲测数据为准**。

---

## 1. 五条硬性价值评判标准

任何宣称“提升 AI 友好度”的改动，不得仅凭主观直觉或单一合成演示验收，必须对照以下 5 条可证伪标准判定：

| # | 标准 | 指标定义 | 判定门槛（通过 / 淘汰） |
| --- | --- | --- | --- |
| 1 | **反事实 A/B 增量（反安慰剂门禁）** | 在盲测隔离任务上对比 **A 组**（纯基线：`check`/`test`/`verify` + 读文档/标准库源码）与 **B 组**（启用目标工具）。 | - **语言/标准库/诊断改动**：必须降低 A 组中位步数、首次报错率或耗时，且不引入回归。<br>- **查询/CLI 工具改动**：B 组必须在**步数与上下文体积**上打平或优于 A 组，或在大型多模块任务上取得更高通过率；若 B 组同时更慢且消耗更多 token，说明对外接口过碎或噪音过高，应**合并简化或删除**而非继续堆标志。 |
| 2 | **首试零错率与单错收敛轮数** | - **FCCR**（First-Compile-Clean Rate）：首次执行 `check`/`test` 即零报错通过的任务占比。<br>- **MTRE**（Mean Turns-to-Resolve per Error）：每类编译/验证错误从首次出现到消除所需的平均修改轮数。 | 优秀诊断应达到 **MTRE ≤ 1.0**（看报错本身即可下一轮直接修对，无需翻源码查原因）；新语言/标准库人体工学优化应推动 A 组 FCCR 稳步提升。 |
| 3 | **零静默安全逃逸（一票否决）** | 通过 `zeno check` 却在运行期触发 UAF、double-free、`SIGSEGV` 或静默语义错误的比例。 | 必须为 **0%**。任何放宽语法/所有权检查导致安全漏洞逃逸到运行期的改动一律判定为负价值。 |
| 4 | **对外 API 复杂度控制** | - **CLI 摩擦率**：因参数用法不一致/非法标志返回退出码 2，或返回截断噪音/零命中的调用占比。<br>- **单概念发现成本（DCC）**：正确使用一个陌生标准库模块或类型所需的查询/读文件次数。 | 目标：**CLI 摩擦率 < 5%**，**DCC ≤ 2 次调用**（例如通过单一 `zeno query show <pkg> <module|type>` 一次性获取类型+方法+特征+契约，而非 10+ 次微查询）。 |
| 5 | **双层可持续验收** | L1 快速自动化代理门禁 + L2 周期性盲测 A/B 基准。 | 每次 PR 必须通过 L1（零 LLM 成本，秒级）；每次工具/诊断体系变更必须跑一次 L2 盲测对照，禁止只用构造演示代替盲测。 |

### 决策矩阵

- **保留并推进**：满足标准 1–4（A 组指标改善，或 B 组在步数/上下文/大仓通过率上对 A 组有净增益）。
- **合并与简化**：工具返回的信息有效，但调用次数过多（DCC > 2）或参数规则不一致（CLI 摩擦率 ≥ 5%），应合并子命令、内敛默认参数并压缩噪音。
- **回滚或删除**：连续两轮盲测 B 组在所有任务类型上均劣于 A 组，或引发静默安全逃逸。

---

## 2. 双层可复用测试体系

### L1：自动化 CI 代理门禁（`scripts/test_ai_friendliness.py`）

零 LLM 调用、确定性、已接入 `scripts/verify_bootstrap.sh`、`scripts/dev_verify.sh` 与 `.github/workflows/ci.yml`（Linux / macOS / Windows 三平台每次编译器/CLI 变更自动执行，< 20s），守住 4 类与盲测强相关的客观不变量：

1. **D1 对外 API 简洁度与负载预算**：
   - `zeno query show <pkg> alloc.json` / `std.sync` / `OrderedMap` / `Vec.tryPush` / `core.traits.Clone` / `core.traits.Iterator` / `TextLines` / `JsonValue` / `core.result.Result` 单次命中（`matchKind` 正确）、输出 `interface` 方法、非样板 trait 实现方法（如 `TextLines.next`）与 `enum` 变体 payload（如 `JsonValue.Object(...)`、`Ok(T)`/`Err(E)`），自动过滤 `Debug`/`Eq`/`Ord`/`Hash`/`Drop` 样板并满足严格字节预算（模块卡片 < 40 KB / `std.sync` < 20 KB、单类型 < 12 KB、单函数 < 1.5 KB）；
   - `zeno query outline --deps --module-graph --compact` 返回精简 `depModules`（< 8 KB，绝不退化为 300+ KB 全量转储）；
   - `zeno query search` 在核心类型（如 `Vec`）上 Top-1 精度 = 100%，且前 15 条无样板噪音。
2. **D2 CLI 表面一致性**：
   - `query context` 支持位置参数 `<symbol>` 且错误时打印子命令专属用法；
   - `query callers` / `impls` 统一接受 `--compact`；
   - `query search` 对 `builtin.*` 不输出错误 `importPath`；
   - `check --fix` 干跑明确提示 `--write`；`fmt --check` 明确输出待格式化文件路径与 `--write` 提示。
3. **D3 高频失败模式自解释诊断集（14 类）**：
   - `E0306` 传递调用链、`E0309` 实例化 `requires` 谓词与 `@NoPanic` 提示、`E0402` 表达位置 `match` 臂自动可修复 `move `（并经 `check --fix --write` 零 UAF 运行通过）、`E1001` 可用字段列表、字符串 `{`/`}` 及 `E0002`/`\{` 转义提示、`move ||` 捕获位置提示、闭包 `-> Type` 省略提示、`import` → `use` 提示、`fn`/`func` → `fun` 提示（顶层与 `impl`/`interface` 成员）、`example "..."` 标识符提示、`E0501` `move x: T` 参数语法提示、验证器不建议作用域外循环体局部变量。
4. **D4 标准库契约诚实性与零摩擦惯用法**：
   - 端到端编译运行：`@NoPanic` 下组合 `Vec.tryPush` + `String.tryFrom`/`tryPush`/`tryPushChar` + `let count = xs.len(); while i < count`、`JsonObjectView.getString`/`getI64`/`getBool`、`Thread.spawn(|| [move q] { while ... { match ... { Some(v) => sum += v, None => break, } } return sum })`。

### L2：6 类正交盲测基准集（`scripts/ai_bench_scaffold.py`）

通过 `python3 scripts/ai_bench_scaffold.py --out out/ai-eval` 一键生成隔离工作区，覆盖 6 个正交能力象限（测试对象禁止读取 `compiler/`、`tests/`、`examples/`、`scripts/`）：

| 编号 | 任务原型 | 考察核心能力 | 评判重点 |
| --- | --- | --- | --- |
| **T1** | **绿地标准库组合**（`kvlog`：JSON + OrderedMap + FS + TempDir） | 陌生标准库 API 发现、零拷贝解析、字符串转义 | DCC（查询次数 vs 读文件数）、FCCR |
| **T2** | **多文件所有权/效果/视图重构**（`recstore`：`@NoPanic` + `from self` + 可失败分配） | 跨文件契约、效果传染诊断、零拷贝借用返回 | 首次报错率、是否误读标准库 |
| **T3** | **严格形式化验证**（`verifiedops`：`zeno verify --tier 2` 零 refuted / 零 unknown） | 契约语法、溢出修复、循环不变量与验证器提示质量 | 迭代轮数、提示是否可直接采用 |
| **T4** | **多线程并发原语**（`workq`：`Shared` + `Mutex` + `Condvar` + `Thread.spawn`） | 移动捕获闭包、自动投影、并发 trait 发现 | 闭包/并发诊断 MTRE、类型特征发现效率 |
| **T5** | **12 模块中型代码库影响分析与修复**（`ledger`：多模块依赖图 + 公共接口兼容） | 规模化代码库导航、调用者/影响面定位（无法靠通读全部文件解决） | **工具组 B 相对基线组 A 的真实规模化优势** |
| **T6** | **跨语言迁移陷阱集**（含 `import`、`move || -> I64`、`"{a:1}"`、`Ok(v) => v`、`@NoPanic` 下 `xs.at(i)`、错字段名） | 纯诊断自解释能力（禁用文档/源码读取，仅靠编译器报错修复） | **纯 MTRE（目标每类错误 ≤ 1.0 轮修复）** |

> 工程规范提示：L2 盲测临时工作区与原始运行日志仅生成在 `out/` 下供本地分析，不提交进 Git 仓库；L1 门禁脚本、L2 脚手架与经评审沉淀的阶段基线结论（[BENCHMARK_REPORT.md](BENCHMARK_REPORT.md)）随代码库持续维护。
