# AI 友好度多轮盲测评测报告

本文档记录 Zeno 面向 AI（及陌生代码接手者）进行体系化优化的**三轮反事实盲测基准数据**、**对照价值判据的客观结论**与**自动化回归入库方式**。评测准则与指标定义见 [EVALUATION.md](EVALUATION.md)。

> **复现入口**：
> - **L1 确定性 CI 门禁（零 LLM 成本）**：`python3 scripts/test_ai_friendliness.py --compiler out/debug/zeno`（已接入 `scripts/verify_bootstrap.sh`、`scripts/dev_verify.sh` 与 `.github/workflows/ci.yml` 三平台 CI）。
> - **L2 标准化 6 类盲测工作区生成器**：`python3 scripts/ai_bench_scaffold.py --out out/ai-eval --tasks t1,t2,t3,t4,t5,t6 --groups a,b`。

---

## 1. 评测方法与实验控制

- **盲测隔离**：每个任务在独立子目录运行，被测 Agent 严格禁止读取 `compiler/`、`tests/`、`examples/`、`scripts/`；通过与否完全由独立 `zeno test` / `zeno verify --tier 2` 二次验收裁决。
- **反事实 A/B 对照**：
  - **A 组（Baseline）**：仅使用 `zeno check` / `test` / `verify`，允许按需查阅 `docs/` 与 `lib/zeno/` 源码（禁止调用 `zeno query`）。
  - **B 组（AI-Tools / ShowAPI）**：启用 `zeno query` 语义查询工具，且 **R3 严格禁止读取任务目录外的 `lib/zeno/` 与 `docs/`**（纯粹验证 CLI 对外 API 的自足性与效率）。
  - **T6（纯诊断 MTRE 组）**：禁止读取任何外部文档与标准库，仅凭编译器报错修复 6 类跨语言迁移与语义陷阱。
- **演进版本里程碑**：
  - **Base**：优化前自举种子基线（`out/bootstrap/zeno`）。
  - **R1（`55cc657`）**：`Vec.tryPush`/`tryWriteU*Le` `@NoPanic`、`[move x]` 闭包循环修复、闭包 `return expr` 推断、非块 `match` 臂语句、`E0306` 调用链、`E1001` 字段列表、`{{`/`}}` 与 `move ||` 诊断、`query outline/search --compact`、`query context --function <example>`。
  - **R2（`c19d064`）**：统一控制流非 Copy `E0402` 健全性（消除 `match` 臂 UAF + `check --fix` 自动修复）、`E0309` 实例化谓词与 `@NoPanic` 提示、`let` 别名等式传播、作用域健全的验证器建议、`query search` 5 层排序与 `--limit`、`--module-graph --deps --compact` `depModules`、类型卡片增强（`viewKind`/`autoProjectsValue`/`traits`/`fields`/`variants`）、`String.try*`/`Box.try*`/`Shared.try*` `@NoPanic`、零拷贝 `JsonObject`/`JsonObjectView.get*`。
  - **R3（`bca38c5` 及后续 3 项精准修补）**：对外查询 API 收敛为一入口 `zeno query show <path> <module|type|symbol>`（默认 root+deps、紧凑分组、自动过滤 `Debug`/`Eq`/`Ord`/`Hash`/`Drop` 样板，并覆盖 `interface` 方法、具体类型非样板 trait 方法与 `enum` 变体 payload）；统一 `query context <symbol>` / `callers --compact` / `impls --compact` / `check --fix` dry-run 提示；补齐 `import`/`fn`/`func`/`example "..."`/`-> Type`/`E0002` 与 `\{` 插值转义、`E0501` 参数语法等迁移诊断。

---

## 2. 定量结果汇总

### 2.1 T1–T4 四类原任务跨轮次演进（Base → R1 → R2 → R3）

| 任务 | 组别 | 轮次 | 耗时 | 步骤数 | 上下文 KB | 编译次数 | Query 次数 | 关键观察 |
| --- | --- | --- | ---: | ---: | ---: | ---: | ---: | --- |
| **T1**（`kvlog`：JSON + OrderedMap + FS） | A | Base | 98.0s | 32 | 80.7 KB | 2 | 0 | 基线 |
| | A | R1 | 106.0s | 38 | 87.7 KB | 3 | 0 | — |
| | A | R2 | 114.0s | 32 | 81.7 KB | 2 | 0 | 首次 0 报错通过 |
| | B | Base | 170.0s | 53 | 123.3 KB | 3 | — | 旧多命令噪音大 |
| | B | R1 | 239.0s | 57 | 133.4 KB | 6 | — | 暴露 `match` 臂非 Copy UAF `SIGSEGV`（R2 根治） |
| | B | R2 | 247.0s | 61 | 122.2 KB | 6 | 20 | 多子命令碎片化导致 20 次查询 |
| | B | **R3 (`query show`)** | **179.0s** | **53** | **111.3 KB** | **5** | **16** | 较 R2 耗时 **-27.5%**、`check --fix --write` 一键修 4 处 `E0402` |
| **T2**（`recstore`：多文件 `@NoPanic` + `from self`） | A | Base | 401.0s | 84 | 169.8 KB | 7 | 0 | 缺 `@NoPanic` 分配 API + `E0306` 不透明 |
| | A | R1 | 94.0s | 37 | 63.1 KB | 3 | 0 | 耗时 **-76.6%** |
| | A | R2 | 102.0s | 34 | 57.8 KB | 5 | 0 | 首编零错 |
| | B | Base | 440.0s | 90 | 202.4 KB | 7 | — | — |
| | B | R1 | 96.0s | 31 | 50.3 KB | 3 | — | 耗时 **-78.2%** |
| | B | R2 | 120.0s | 38 | 63.1 KB | 4 | 11 | — |
| **T3**（`verifiedops`：`zeno verify --tier 2`） | A | Base | 77.0s | 30 | 41.3 KB | 6 | 0 | — |
| | A | R1 | 59.0s | 23 | 26.4 KB | 4 | 0 | — |
| | A | R2 | 57.0s | 20 | 24.8 KB | 3 | 0 | 首编零错，验证器建议作用域健全 |
| | B | Base | 97.0s | 31 | 45.1 KB | 7 | — | — |
| | B | R1 | 68.0s | 23 | 39.0 KB | 4 | — | — |
| | B | R2 | 77.0s | 25 | 41.6 KB | 4 | 4 | — |
| **T4**（`workq`：多线程 `Shared`/`Mutex`/`Condvar`） | A | Base | 140.0s | 47 | 77.4 KB | 5 | 0 | — |
| | A | R1 | 84.0s | 32 | 68.8 KB | 3 | 0 | 耗时 **-40.0%** |
| | A | R2 | 116.0s | 36 | 72.5 KB | 3 | 0 | 首编零错 |
| | B | Base | 214.0s | 72 | 148.4 KB | 6 | — | — |
| | B | R1 | 132.0s | 37 | 71.7 KB | 4 | — | — |
| | B | R2 | 147.0s | 53 | 108.5 KB | 5 | 19 | 旧多命令碎片化导致 19 次查询 |
| | B | **R3 (`query show`)** | **114.0s** | **34** | **62.2 KB** | **4** | **9** | 较 R2 查询 **-52.6%**、上下文 **-42.7%**，**全面反超 T4-A** |

- **语言 + 标准库 + 诊断总收益（A 组 T1–T4 合计）**：从 Base 的 `716.0s / 193 steps / 369.2 KB / 20 runs` 降至 R2 的 **`389.0s (-45.7%) / 122 steps (-36.8%) / 236.9 KB (-35.8%) / 13 runs`**，且 R2 达到 **4/4 首编零报错（FCCR = 100%）**。

### 2.2 T5（12 模块 `ledger` 跨模块影响分析与契约修复）反事实 A/B

| 组别 | 耗时 | 步骤数 | 上下文 KB | 编译次数 | Query 次数 | 读取文件数（任务内 + 外部） | `zeno verify` |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| **T5-A**（无 `query` 基线） | 114.0s | 39 | 44.0 KB | 3 | 0 | **18**（全部 12 源码 + 清单 + 5 份文档） | 2/2 proved |
| **T5-B**（`outline --module-graph` + `show` + `callers`） | **80.0s** | **26** | **29.5 KB** | **2** | **6** | **4**（跳过全部 8 个干扰模块，0 外部文档） | 2/2 proved |
| **净增益（B vs A）** | **-29.8%** | **-33.3%** | **-33.0%** | **-33.3%** | — | **-77.8%** | 0 逃逸 |

### 2.3 T6（6 类跨语言迁移与语义陷阱，纯诊断盲修）

- **约束**：禁用所有外部文档与标准库文件读取，单文件包含 `import`、`"{...}"` 插值转义、`example "..."`、`move || -> I64`、`@NoPanic` 下 `xs.at(idx)`、`E0501` 借用参数 move、`E0402` 缺失 `move`、`E1001` 错字段名。
- **实测结果**：**86.0s / 26 steps / 21.0 KB / 5 runs**，0 次外部文件读取，`zeno test` 100% 通过。
- **单错修复轮数（MTRE）**：**1.0 / 错误**（每一类独立错误均在见到诊断后的下一轮一次性修通；总计 5 轮仅因前 3 处语法错误在解析阶段相互遮挡）。

---

## 3. 对照五条硬性价值判据的结论

| 判据 | 实测结论 | 证据摘要 |
| --- | --- | --- |
| **1. 反事实 A/B 增量** | **通过（分层结论清晰）** | - 语言/标准库/诊断在 A 组带来 **-45.7% 耗时 / -36.8% 步骤 / -35.8% 上下文**。<br>- 反证了“碎片化多命令查询”为负价值（R1/R2 中旧 `search`/`outline`/`context` 组合使 B 组持续慢于 A 组）；收敛为单一 `zeno query show` 后，T4-B 反超 T4-A、T5-B 取得全维度 **~30% 净收益**。 |
| **2. FCCR 与 MTRE ≤ 1.0** | **通过** | A 组 T1–T4 达到 4/4 首编零错；T6 零文档盲修达到单错 **MTRE = 1.0**。 |
| **3. 零静默安全逃逸** | **通过（0%）** | R1 暴露的 `match` 臂非 Copy UAF 已在 R2 统一控制流 `E0402` 检查中根治（并附 `check --fix` 自动修复）；T5 `zeno verify` 保持 0 refuted / 0 unknown / 0 trust。 |
| **4. 对外 API 复杂度控制** | **通过** | `zeno query show` 将 T4-B 查询数减半（19 → 9），并在 R3 后进一步补齐 `interface` 方法、具体类型非样板 trait 方法（如 `TextLines.next`）与 `enum` 变体 payload（如 `JsonValue.Object(...)`），消除二次查询。 |
| **5. 双层可持续验收** | **已入库** | L1 门禁 [test_ai_friendliness.py](../../../scripts/test_ai_friendliness.py)（4 维度、14 类诊断）已接入 `verify_bootstrap.sh`、`dev_verify.sh` 与三平台 CI；L2 脚手架 [ai_bench_scaffold.py](../../../scripts/ai_bench_scaffold.py) 随仓库长期维护。 |

---

## 4. 已知边界与后续演进护栏

- **多模块单包小项目（如 T1 跨 8+ 标准库模块）**：当源码就在本地磁盘时，纯 CLI 无源码模式（T1-B，179s）仍慢于直接读本地源码（T1-A，114s）；后续若继续优化查询工具，**只允许合并/提纯信息密度（例如 R3 后补齐的 `enum` payload 与 trait 方法），禁止新增碎片子命令或标志**。
- **任何新增“AI 友好”特性必须先通过 L1 确定性门禁，再在 [ai_bench_scaffold.py](../../../scripts/ai_bench_scaffold.py) 生成的隔离工作区中给出反事实 A/B 证据后方可定型**。
