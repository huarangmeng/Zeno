# 测试与准入

## 大工程冷、热 IR 对照

全量双代自举在默认编译器工程上额外运行 `scripts/test_compiler_incremental_ir.py`。跨代 IR 一致不能替代这个检查：同一个编译器从冷源码和热查询分片恢复函数时，分配 MIR 索引的顺序可能不同。

单独复测：`python3 scripts/test_compiler_incremental_ir.py --compiler /path/to/sdk/bin/zeno`。脚本复制工程到临时目录，连续替换等长诊断，每次分别使用原缓存和新的空缓存，在相同项目路径比较完整多单元 IR 清单，并运行两份程序核对诊断。对照包含脏单元以外的根单元及上游包，不删除用户缓存。使用独立自举编译器时，应按正常构建方式提供运行时目录。

## 标准库日常改动：按行为选测

从仓库根目录，用已有的仓库编译器和与当前源码兼容的宿主运行时执行 `zeno test`。例如，修改 `BitVec.truncate` 后先复现截断再增长的边界，再运行同一模块的其他用例：

```sh
out/debug/zeno test lib/zeno/alloc --filter tests.bitSet.bitVecTruncateThenRegrowClearsDiscardedBits --exact
out/debug/zeno test lib/zeno/alloc --filter tests.bitSet.
```

| 改了什么 | 日常最小验证范围 |
| --- | --- |
| 只改说明文字 | 核对命令、示例名和链接；无需执行行为测试。 |
| 一个回归用例、一个模块的私有实现 | 在所属包的 `tests/` 新增或更新行为用例，运行该用例或相关模块。共用测试夹具的变更须包含使用它的用例。 |
| 公开行为、错误、所有权或共享实现 | 运行该模块及直接或间接受影响的调用方用例。例如，修改 `BufReader.fillBuf` 除 `tests.buffered.` 外还运行 `tests.json.`；无法界定影响时运行有关包。 |
| runtime 实现、平台后端或 C ABI | **先重编当前 runtime**，通过 `ZENO_RUNTIME_DIR` 指向新归档，再运行对应包用例。导出、布局、宿主行为或平台分支变化时，加跑相关原生烟测或目标平台验证；旧归档通过不能证明新实现正确。 |
| 编译器内建语义、测试运行器或发布工具链 | 按变更增加编译器、规格、流水线或自举门禁。CI 和发布仍执行下述矩阵。 |

按测试文件定位：`lib/zeno/alloc/tests/deque.zn` 对应过滤串 `tests.deque.`，源码白盒用例使用生产模块名，例如 `std.buffered.`。不确定全名时先运行 `zeno test <pkg> --list`。过滤限制**执行的用例**；前端仍可能读取、检查其他模块。`--affected` 当前不根据 Git 差异或调用图自动选择普通包测试。

用例断言外部可观察的结果：正常输入、空和边界输入、失败后的状态，以及后续能否重试或继续读取。按行为模块放置；不要为测试数量而复制实现、要求随机值非零或把性能数字作为功能断言。新增一个用例不需要维护用例数量清单。

修改 runtime 后，在仓库根目录可只重建宿主 Debug 归档并运行相应模块，不必先自举编译器。例如（POSIX shell，需兼容的本地编译器、clang 和 ar）：

```sh
mkdir -p out/unit-runtime &&
out/debug/zeno build lib/zeno/runtime --emit obj -o out/unit-runtime/runtime.o &&
ar rcs out/unit-runtime/libzeno-runtime.a out/unit-runtime/runtime.o &&
ZENO_RUNTIME_DIR="$PWD/out/unit-runtime" out/debug/zeno test lib/zeno/runtime --filter tests.poll.
```

## 包分层、编译顺序与验证范围

后续迭代按“改动面 → 依赖闭包 → 验证层级”选测，避免把所有修改都交给全量自举，也避免只跑局部用例而漏掉 ABI、缓存或下游契约。

### 依赖与编译顺序

| 顺序 | 包 | 直接依赖 | profile | 作用与产物 | 刷新规则 |
| --- | --- | --- | --- | --- | --- |
| 0 | 种子工具链 | — | hosted | 已有 `zeno` CLI 与宿主运行时归档 | 只作为种子，不用来判断当前源码是否正确 |
| 1 | `lib/zeno/core` | 无 | freestanding | 无堆、无宿主的基础抽象和编译器内建声明 | 修改后重新检查/测试 `core`；影响编译器内建时必须扩大 |
| 2 | `lib/zeno/runtime`、`lib/zeno/alloc` | 两者都只依赖 `core`，可并行 | `runtime` hosted，`alloc` freestanding | `runtime` 提供 C ABI 宿主能力；`alloc` 提供拥有型容器与文本/JSON | 修改 `runtime` 必须先重编 `libzeno-runtime.a`（Release 还需 `.bc`） |
| 3 | `lib/zeno/std` | `core` + `alloc` + `runtime` | hosted | IO、文件、进程、同步、任务等标准库 | 测试必须使用当前源码对应的宿主运行时归档 |
| 4 | `compiler/engine`（`compiler` 库） + `compiler/verifyKernel` + `compiler/verify` | `core` + `alloc` + `std` | hosted | 编译器核心库与验证库，由 CLI/引擎应用链接 | 编译器库变化必须重建 CLI |
| 5 | `apps/cli`、`apps/zeno-core`、`apps/llvm-worker` | `core` + `alloc` + `std` + `compiler`（`cli` 另含 `verify`） | hosted | 用户入口 `zeno`（含常驻服务与基准分析）、自举最小引擎与隔离 `libLLVM-23` worker | 任何 CLI 或编译器变更后测试前都要重建 CLI |
| 6 | 基准应用、`examples` | 被测包 + `bench`/`std` | hosted | 端到端可执行产物 | 由当前 CLI 构建并用当前运行时执行 |

编译器与运行时互相依赖：`runtime` 源码由现有编译器编译，而编译器二进制又链接宿主运行时归档。普通迭代先重编受影响的运行时或 CLI；自举链用代数解决这个环：

```text
seed -> engine1 -> runtime1 -> engine2 -> runtime2 -> 固定点校验
                                                    -> 用 engine2 + runtime2 构建 CLI2
                                                    -> CLI2 执行全量测试/规格/流水线
```

`zeno test <pkg>` 的测试包也在目标包之后编译：`core`/`alloc` 的黑盒测试可声明 `std` 测试依赖，`std` 测试依赖 `core`/`alloc`，`compiler`/`bench`/`cli` 测试只使用内建依赖；宿主运行时归档是所有 hosted 测试与应用的链接前提。

### 验证层级与停止条件

| 层级 | 目的 | 典型入口 | 何时停止在这一层 |
| --- | --- | --- | --- |
| L0 静态/文档 | 确认文字、命令、脚本语法和链接有效 | `bash -n`、命令帮助、`zeno check` | 只改说明/注释/链接，或只改私有测试预期；不触发行为测试 |
| L1 包内行为 | 验证所属包的可观察行为 | `zeno test <pkg> --filter <module>.` | 改动局限在包内私有实现、单个回归用例或不改变公开契约的模块 |
| L2 受影响集成 | 验证跨包直接调用方、编译器/CLI/基准联动 | `scripts/dev_verify.sh`、定向 `run_spec_tests.py --category/--filter`、运行时重建 + `tests/runtime/run_smoke.sh`、CLI/benchmark 烟测 | 变化只影响明确的直接调用方，且不触及 ABI、缓存键、公开协议或目标分支 |
| L3 全量 CI | 验证跨平台、全部规格、包测试、示例和 SDK 分发 | CI 三平台任务、`run_spec_tests.py` 全量、`toolchain_sdk.py pack` + `test_compiled_package.py`、`verify_bootstrap.sh --single-generation` | 发布前 PR 的常规门禁 |
| L4 发布/自举 | 验证双不动点、跨代 IR、零 C++ 依赖和全量回归一致性 | `verify_bootstrap.sh`（含 `--release`、`--compare-spec`、`--verify-binary`）、`test_compiler_incremental_ir.py` | 定时全量、发布或修改自举/代码生成/运行时 ABI 时 |

### 按改动面选择验证范围

| 改动面 | 必跑最小集 | 触发扩大验证的条件 | 不应做的事 |
| --- | --- | --- | --- |
| `docs/**`、注释、命令示例 | L0：核对命令、链接和脚本 `--help`/`bash -n` | 命令或契约示例改变时同步更新 `CLI_CONTRACT.md` 并跑对应命令烟测 | 为纯文档改动运行编译、规格或自举 |
| `lib/zeno/core` 私有实现/单模块测试 | L1：`zeno test lib/zeno/core --filter tests.<module>.` | 改公开类型、布局、内建声明、预导入或编译器降级 → 加 `alloc`/`std` 受影响测试、`compiler` 自测、`compile-pass`/`compile-fail`/`codegen-*` 对应用例 | 只改私有模块却运行全量自举 |
| `lib/zeno/runtime` | **先重编宿主运行时归档**，再跑 `zeno test lib/zeno/runtime` 和 `tests/runtime/run_smoke.sh`；受影响 `std` 模块必跑 | 导出符号、C 布局、平台分支或 ABI 变化 → 加 `tests/ffi/run_smoke.sh`、跨目标 `check`、`std` 调用方测试，最终跑单代/双代自举 | 用旧 `libzeno-runtime.a` 跑测试并据此声称 runtime 正确；只跑 `runtime` 不验证宿主行为 |
| `lib/zeno/alloc` 私有实现/单模块 | L1：`zeno test lib/zeno/alloc --filter tests.<module>.` | 改公开容器/文本/JSON 行为或共享分配器逻辑 → 加直接受影响的 `std` 模块测试（如 `tests.json.`、`tests.buffered.`、集合调用方）和 CLI 构建检查 | runtime/compiler 未变却默认重建运行时或跑全量规格 |
| `lib/zeno/std` 单模块 | L1：`zeno test lib/zeno/std --filter tests.<module>.`（必要时先重编 runtime） | 改 IO、进程、任务、同步、时间等共享能力 → 加受影响模块、examples/CLI 烟测；改平台分支 → 跨目标 `check` 和对应原生烟测；改 runtime 接口 → 回到 runtime 行执行完整链路 | 只验证单个模块而不管共享实现的下游调用方；用旧运行时归档 |
| `compiler` 前端/语义/所有权/契约 | L2：`scripts/dev_verify.sh` 默认闭环（重建 CLI、反向 `check compiler`、`test compiler`、流水线回归），再按类别跑规格 | 改词法/语法/类型/诊断 → `compile-pass`/`compile-fail` 定向；改清单/包解析 → `manifest-*`/`package-*`；改上下文/预览/发现/格式化/修复 → 对应 `context-query`/`patch-preview` 及脚本定向用例；改代码生成/布局/ABI → 加 `codegen-*`、runtime 重编与 FFI 烟测；改缓存/快照/增量 → `test_build_pipeline.py` 与 `test_compiler_incremental_ir.py`；改自举/发布路径 → 单代再到完整双不动点 | 用旧的 `out/debug/zeno` 验证新编译器；改编译器内建却只跑 `test compiler` 而不跑受影响 runtime/std |
| `compiler` 引擎入口/选项/会话 | L2：`scripts/dev_verify.sh --no-self` 或重建 CLI + `zeno check compiler` + 编译器自测；涉及常驻服务或 `daemon stdio` 时跑 `scripts/test_daemon.py` | 会话协议或构建参数变化 → 加流水线回归、相关 spec/脚本；影响自举命令面 → 单代自举 | 改会话协议却不验证常驻/增量路径；改引擎入口后只测旧 CLI |
| `apps/cli` 基准分析模块 (`cli.bench.*`) | L1：`zeno test apps/cli`（含 `benchAnalysis` 与 `benchProtocol` 黑盒测试） | 改报告 schema/摘要/序列化 → 全包测试 + 重建 CLI + `benchmark --save` / `compare` / `promote` 烟测 | 只测统计函数而跳过 CLI 端到端；改协议却不验证旧报告拒绝/摘要校验 |
| `apps/cli` 解析/分发/UX | L2：重建 CLI、`zeno test apps/cli`，并烟测受影响命令（`--version`/`--help`、`check`、`build`、`test`、`benchmark compare/promote` 等） | 改命令契约/退出码/输出格式 → 更新 `CLI_CONTRACT.md` 并加对应命令回归；依赖的 `compiler` 公共接口变化 → 重建并跑对应包测试；改 `daemon`/`cache`/`stats` 等长驻命令 → 对应脚本回归 | 只更新了 CLI 参数却用旧二进制验证；把参数解析改动扩散成全量自举或全量 runtime 重建 |
| `examples/`、`tests/spec/` 单个用例 | L0/L1：只跑该文件或该分类；语法/期望诊断改动跑对应单用例 | 批量改分类或公共夹具 → 跑该分类全量；影响诊断协议 → 跑全平台/双代一致性 | 改一个 spec 文件就重跑全量自举 |
| `scripts/`、CI 配置 | L0：`bash -n`/`--help`/Python 编译检查；运行受影响的单个门禁 | 改引导、包测试清单或回归驱动 → 跑相应单代门禁并在 CI 验证；改发布脚本 → SDK pack 与搬迁安装验证 | 把脚本改动当成产品代码全量跑规格；或只做语法检查不验证实际门禁入口 |

### 编译与验证的执行顺序

1. **先判定改动闭包**：从改动文件映射到所属包，再沿依赖方向列出直接下游；`runtime` 改动的下游包含所有 hosted 编译产物，`core`/`alloc`/`std` 的公开接口改动会影响 `compiler`、`bench` 和 `cli` 的检查与构建。
2. **先刷新前提产物**：
   - `runtime` 源码变化：先用当前可用 CLI 重编 `out/unit-runtime/libzeno-runtime.a`（发布路径还需 `.bc`），并把 `ZENO_RUNTIME_DIR` 指向它；此后的 `test`/`build`/运行才有效。
   - `compiler/` 或 `apps/cli` 源码变化：先重建独立 CLI（或直接让 `scripts/dev_verify.sh` 完成），不要用旧的 `out/debug/zeno` 测试新源码。
   - `bench` 源码变化：重建 CLI 以验证 benchmark 编排与新库兼容。
3. **先跑拥有者的包内测试**：按 `[tests.dependencies]` 编译测试包；过滤只用于同一包内模块，共享夹具/公开行为变化必须包含所有使用该夹具的用例。
4. **再跑集成层级**：按上表的扩大条件决定是否运行编译器自测、对应规格分类、运行时/FFI 烟测、流水线或 CLI 端到端。
5. **最后才升级到 L3/L4**：跨平台、SDK 搬迁、单代自举、双不动点和发布结论属于发布门禁；日常迭代不因单个私有改动触发，但触及公共契约、ABI、缓存或自举面时不能跳过。

### 防止缺少验证的硬约束

- **运行时归档必须对应源码**：`lib/zeno/runtime` 的任何行为修改都必须重编归档并让测试通过 `ZENO_RUNTIME_DIR` 使用新归档；旧归档通过测试不能证明新实现正确。
- **CLI 必须对应源码**：`compiler/`、`apps/cli` 以及它们依赖的 `std`/`alloc` 变化都会改变 CLI 或其运行结果；验证前必须重建 CLI，优先使用 `scripts/dev_verify.sh` 或自举驱动。
- **公共契约要向下游扩散**：公开 API、错误/所有权、效果/契约、布局、报告/JSON 协议、清单/Lock、缓存键、快照 ID、CLI 输出或退出码变化，必须同时验证直接调用方、`Zeno.api`/规格或流水线，以及文档。
- **新包必须进入路由**：新增包（如 `apps/cli`、`compiler/verify`）应明确归属到 `zeno test <pkg>`、CI 或平台条件门禁，不能默认被旧的包测试列表忽略。当前 `scripts/run_spec_tests.py` 的 `package-tests` 已覆盖 `compiler`/`runtime`/`core`/`alloc`/`std`/`verifyKernel`/`verify`/`cli`。
- **平台分支要选目标**：`runtime`/`std`/`compiler` 按宿主三元组分支的代码，除宿主测试外至少做目标 `check`；涉及 ABI 或原生行为的改动要跑对应平台的原生烟测。
- **性能不是功能证明**：基准库测试验证单位、边界、观察语义和失败状态；性能结论另走 `BENCHMARK_DESIGN.md` 的固定机器与比较门禁，不用一次纳秒数替代正确性。

### 防止过度验证的硬约束

- `docs/`、注释、链接、纯测试命名/说明和不改变公开行为的私有重构不触发编译、运行时重建或自举；L0/L1 通过即可停止。
- 单模块私有行为优先用 `--filter` 收敛到该模块和共享夹具使用者，不默认跑整包、全量 spec 或跨平台矩阵。
- `runtime` 未变时不默认重建运行时；`bench`/`cli` 文档或纯参数改动不默认跑自举双不动点；只有触及自举源码、代码生成、运行时代码生成或发布产物时才运行 L4。
- 跨平台矩阵、SDK 搬迁、双不动点比较和全量 `examples` 属于 CI/发布门禁，不在每次本地私有修改时重复执行。

## 当前测试矩阵

- **改动面自动路由**（[classify_changes.py](../../scripts/classify_changes.py)）：直接解析工作区各包的 `Zeno.toml` 自动推导反向依赖闭包（无需手写文件级白名单，未知路径安全回退全量），统一分为 `docs-only`、`tests-only`、`pkg-scoped` 与 `full` 四档，并经 [ci_run_platform.sh](../../scripts/ci_run_platform.sh) 统一驱动 POSIX CI。纯文档改动仅跑 L0 跳过三平台；纯测试/spec/`benchmark/` 改动直接复用已校验种子；**CI 不执行任何计时基准**（仅在受影响包变更时做 `zeno benchmark check <pkg>` 编译检查），本地开发者可通过 `zeno benchmark <pkg>` 或 `scripts/dev_verify.sh --changed --with-bench` 按需运行。
- **日常快速自验证**（[dev_verify.sh](../../scripts/dev_verify.sh)）：支持 `--changed`（按当前工作区/分支改动面自动选测与检查受影响包的 `benchmark/` 编译，加 `--with-bench` 可在本地额外串行执行受影响的计时基准，配 `--dry-run` 可预览计划）；默认以 `-O0` 单趟构建独立 CLI（`apps/cli`，内含 `compiler/engine` 编译器核心库）到 `out/debug/zeno`，反向 `check compiler/engine`、运行 `zeno test compiler/engine`（编译器全部内置 `example` 单元测试）、构建流水线回归与 AI 友好度确定性门禁（`scripts/test_ai_friendliness.py`，亦可经 `--ai-eval` 单独触发）；显式 `--release` 时改用 `-O3` + ThinLTO 构建优化产物。`--with-runtime` 按编译顺序先用种子重建当前源码的宿主归档，再构建链接新运行时的 CLI，并用新 CLI 重新生成运行时归档、执行烟雾测试和跨目标检查。
- **运行时 ABI 烟雾与基准测试**（[tests/runtime/run_smoke.sh](../../tests/runtime/run_smoke.sh)）：校验 `libzeno-runtime.a` 完整导出预期的 `runtime.<mod>.<name>` 符号，并行运行功能烟雾测试（支持 `--smokes all|none|csv` 按改动面过滤）；本地按需可在安静窗口串行运行运行时基准（`task_fairness_bench`、`poll_pipe_bench`、`net_bench`，经 `--bench-only --benches <csv>` 选测，CI 默认不运行计时基准）。
- **原生 C 互操作**（[tests/ffi/run_smoke.sh](../../tests/ffi/run_smoke.sh)）：用 C 调用 Zeno 导出，也从 Zeno 调回 C，验证指针传递的内联数组布局和窄整数调用约定；双不动点门禁执行此测试。
- **规格与示例测试**（[scripts/run_spec_tests.py](../../scripts/run_spec_tests.py)）：驱动 `zeno` 运行 [tests/spec](../../tests/spec)、原生包测试（`compiler`/`runtime`/`core`/`alloc`/`std`/`cli`/`bench`，支持 `--packages` 按改动面收敛）与 [examples](../../examples)。规格及示例的数量由脚本按当前源码发现，以当次报告为准。
- **包级测试**（`zeno test <pkg>`）：自动运行目标包 `src/` 中的白盒 `example` 与同级 `tests/**/*.zn` 黑盒集成测试；`core`/`alloc`/`std`/`runtime` 的测试位于各自 `tests/` 目录，`compiler/engine` 当前以内置白盒 `example` 为主，`apps/cli` 的白盒示例位于 `src/main.zn`、离线基准分析与协议黑盒测试位于 `apps/cli/tests/`；`lib/zeno/std/tests/test.zn` 是 `std.test` 框架自身的黑盒测试。
- **跨平台 CI**（[工作流](../../.github/workflows/ci.yml)）：先运行轻量 `changes` 作业（L0 脚本语法/单测 + `classify_changes.py` 改动面分类；`master` 推送以滚动种子 `SEED_COMMIT` 为基准做 diff，确保并发取消不会漏验前置提交），再按受影响闭包在 Linux x86_64、macOS arm64 与 Windows GNU 上仅执行必要的构建、烟雾、子系统基准与规格分类；仅变更测试/示例/基准应用时直接复用已校验种子跳过重复编译。仅当工具链/标准库/运行时源码变化且三平台全部通过时，`master` 的 `publish` 作业才会更新滚动种子 Release `sdk-seed`（不逐提交新建 Release）；完整双不动点门禁由 `bootstrap-fixed-point` 作业每日定时或手动 `workflow_dispatch`（`full_bootstrap=true`）运行。若 macOS 作业因 GitHub 托管 runner 容量不足在未分配机器时被取消，[重试工作流](../../.github/workflows/ci-retry.yml) 会仅重跑该作业（最多 5 次尝试），真实测试失败不会触发自动重试。

- **双不动点门禁**（[verify_bootstrap.sh](../../scripts/verify_bootstrap.sh)）：默认以 `-O0` 构建各代以加快本地验证；显式 `--release` 时改用 `-O3` + ThinLTO（链接运行时 `.bc`）构建并发布优化产物或种子。复验运行时与编译器的 LLVM IR 字节一致、零 C++ 动态库依赖、运行时 ABI、[C ABI 烟雾测试](../../tests/ffi/run_smoke.sh)、编译器自测与[真实构建及增量回归](../../scripts/test_build_pipeline.py)；随后用引擎和当前运行时构建独立 CLI，并以该 CLI 执行测试与规格。通过后发布独立 CLI 为 `out/bootstrap/zeno`，附带 `out/bootstrap/libzeno-runtime.a` 与 `out/bootstrap/libzeno-runtime.bc`。`--single-generation` 仅用种子编译当前源码一代并跳过双不动点复编，供 CI 快速验证使用。
- **常驻服务与后端专项回归**：
  - `scripts/build_llvm_worker.sh` + `scripts/test_daemon.py`：构建隔离的 `zeno-llvm-worker`（`apps/llvm-worker/`），一站式验收纯 Zeno 多路复用常驻主控 `zeno daemon serve`（零 `libLLVM` 驻留）、0ms 内核锁选主、多工作区并发与 L0 零队头阻塞、Single-Flight 去重、`SharedMemory` 零拷贝 `libLLVM-23` 批量编译与 `SIGKILL` 崩溃自愈、`ZMirWire` 直接降级、Debug 包级动态库拆分与极速链接器、并行单线程 fork 隔离 `JitWorkerPool` 与 `test-hit` 故障矩阵、Debug 多态泛型 IR 缩减与四模式等价、实时 `FRAME_STDERR` 流式回传与 `SIGINT` 取消、统一 `zeno lsp` 共享快照以及 `daemon stdio` 覆盖层会话。

## 单元测试框架

### 测试放置

| 位置 | 用途 | 约定 |
| --- | --- | --- |
| `<pkg>/src/**/*.zn` 的 `example` | 白盒单元测试：私有函数、内部不变量 | 保持少量、就近放置；`core`/`alloc` 等 freestanding 源码只使用内建 `expect`，不导入 `std.test`；生产构建与链接不包含 `example` |
| `<pkg>/tests/**/*.zn` | 黑盒单元测试（默认位置） | `zeno test <pkg>` 自动发现为独立 `tests` 包，仅可访问目标包 `pub` 接口；同目录可通过 `use tests.<mod>` 复用辅助模块；外部包放在 `[tests.dependencies]` |
| `<pkg>/benchmark/**/*.zn` | 黑盒基准模块 | `zeno benchmark check <pkg>` 单独检查；可导入被测包、同单元模块和 `[benchmark.dependencies]` 中的包；不参与普通构建或测试 |
| `<pkg>/tests/fixtures/*` | 静态数据夹具 | 仅 `.zn` 会被当作测试模块加载；数据文件使用其他扩展名 |
| `tests/spec/**` | 语言、诊断、工具链契约 | 由 `scripts/run_spec_tests.py` 驱动，不是包内单元测试 |
| `tests/runtime`、`tests/ffi` | 运行时 ABI 与 C 互操作烟雾测试 | 由 `run_smoke.sh` 驱动，保持独立 |

测试全名为 `<modulePath>.<exampleName>`，执行与报告顺序固定按 `(modulePath, exampleName)` 字典序。`--filter <pattern>` 为子串匹配，`--exact` 匹配完整测试名。

### `std.test` 与 `expect`

- `example` 块仍是唯一测试声明；`expect expr` 是零依赖主断言，`expr` 必须为 `Bool`，失败由编译器写入带行号的消息。
- `std.test`（`lib/zeno/std/src/test.zn`，纯 Zeno、hosted、无新增运行时 ABI）提供可选富断言：`assertEq<T: Eq + Debug>`、`assertNe<T: Eq + Debug>`、`assertTrue`、`assertFalse`、`assertApproxEq(F64, F64, epsilon)`、`fail(message)`。通过路径只比较不分配，仅失败时经 `Debug` 格式化 `actual`/`expected` 后 panic。
- 现有 `core`/`alloc`/`std`/`runtime` 黑盒测试已迁移为 `expect` 与 `std.test` 混合使用：可打印值比较优先使用 `assertEq`/`assertNe`，复杂布尔条件保留带确切行号的 `expect`。核心错误/策略/JSON 枚举、`Option<T>`、`Result<T, E>`、`Slice<T>` 及 `std` 错误/状态/时间类型提供显式 `Debug` 实现；`core/tests/format.zn`、`core/tests/optionResult.zn`、`alloc/tests/format.zn` 与扩充后的 `std/tests/test.zn` 覆盖基础库格式化、组合子与断言行为。原 `tests/spec/compile-pass` 中偏标准库行为的 `VecIntoIter`、`Map` 位置遍历与浮点/Unit `Hash` 用例也已迁入 `alloc/tests/{vec,map}.zn` 与 `core/tests/hashAlgorithms.zn`；`tests/spec/` 只保留语言语义、契约、派生与工具链契约用例。
- 断言函数不拥有测试运行器；测试发现、选择、构建、执行和报告均由 `zeno test` 内建驱动完成，不需要用户编写 `main`、注册测试或携带测试上下文参数。

### 报告

- 默认文本（`--diagnostic-format text`）输出逐条 `test <fullName> ... ok|FAILED`、失败详情汇总块（测试声明位置、失败首行、panic 源码位置、信号/退出码与 `replay: zeno test <input> --exact <fullName>`）以及 `test result: ok|FAILED. X passed; Y failed; Z skipped in Nms`；诊断输出到 stderr。
- `--report-json <path>` 原子写出 `schemaVersion: 1` 报告：`package`、`status`（`ok`/`failed`）、`summary`（`total`/`passed`/`failed`/`skipped`/`durationMs`）与 `tests[]`（`name`/`module`/`file`/`line`/`status`，失败项含 `failure.kind`（`assertion`/`panic`/`signal`）、`failure.message`、`failure.detail`）。报告文件独立于 `--diagnostic-format json` 的诊断流。
- 测试失败不会阻止后续测试：进程因 `expect`/panic/信号中止后，驱动记录失败项并从下一条测试继续执行，直至报告全部失败。
- `--list` 仅执行前端发现并按稳定顺序输出完整测试名；`--filter` 零匹配报告诊断并退出 `1`。

### 缓存与执行性能

- 测试 harness 缓存在 `<buildRoot>/test/<package>.harness[.exe]`，同级 `.tests` 清单记录顺序测试名。快照回执覆盖清单/锁文件、`src/`、`tests/`、内建 `std.test`、工具链与选择参数（`--filter`/`--exact`）。
- 快照命中时直接执行缓存二进制：不解析源码、不检查、不生成 LLVM IR、不调用 clang、不链接；测试失败后的续跑同样复用缓存二进制。
- 运行期通过内部参数 `--zeno-test-start=<n>`/`--zeno-test-end=<n>` 选择测试序号区间（辅助直接读取 argv，零分配），正常路径不按测试创建子进程；每个测试仅写两条 stderr 事件标记。
- 热缓存重复运行 `zeno test <pkg>` 的目标与结构门禁见 [性能验收](PERFORMANCE.md)。

## 规格测试分类

每个独立 `.zn` 文件在隔离模块中检查，默认 hosted，`compile-pass` 应通过检查和文件中的 `example`。`compile-fail` 必须在标记行报告 `expected-error[E....]`，不能靠其他错误、崩溃或未实现诊断通过。机器诊断按 [编译协议](COMPILATION.md) 校验。

| 类别 | 关键断言 |
| --- | --- |
| `compile-pass` | 显式收窄来源、默认来源并集、视图结构体继承来源、借用返回模式与 `MapSlot`、`MutexGuard` 自动投影、组合约束、常量调用、所有权交付与失败传播、`ErrorFrom` 转换、回绕运算、拆开自身 |
| `compile-fail` | 来源超出声明、局部或间接逃逸、视图进入可逸出字段、视图失效、可写视图别名与重借用冲突、`MutexGuard` 视图逃逸、`let` 取可写访问、遗漏移动、状态表缺项、传递效果、实现超出接口效果、`@NoPanic` 下未证明的溢出、注解目标错误、未完成表达式、async 跨挂起点持有局部视图或 `MutexGuard` |
| `manifest-pass`、`manifest-fail` | 仅解析目标配置，检查字段、授权、分配和失败策略。错误原因对齐文件内标记 |
| `package-fail` | 独立清单和可选锁文件，验证相对路径、精确来源、权限和固定版本。以离线输入验证，不访问远端 |
| `incremental-pass`、`incremental-fail` | 比较改动前后指纹、受影响闭包和诊断顺序。失败样本描述应被拒绝的缓存键或错误顺序 |
| `codegen-pass`、`codegen-fail` | 从 TOML 的源码段生成布局与代码。负例要求验证器拒绝给出的错误布局，源码本身可以合法 |
| `package-tests` | 对 `compiler`/`runtime`/`core`/`alloc`/`std`/`cli` 执行 `zeno test <pkg> --diagnostic-format json`，验证 `src/` 白盒 `example` 与同级 `tests/` 黑盒测试均通过 |

## 必须补齐的端到端检查

- 将 [示例](../../examples) 作为独立程序或库检查。运行 `hello.zn` 和 `example`，验证 UTF-8 前缀、主题继承、禁用样式、错误传播与转换、词法分析器视图和整数溢出检查。在 Debug 和 Release 比较输出及资源释放顺序。
- 延期特性的示例以同行的 `expected-error[E....]` 标注预期诊断。规格驱动要求 `zeno check` 通过，并要求 `zeno test` 在标注位置报告相应的延期诊断。
- 以同一未完成函数请求草稿和普通检查。草稿报告预期类型、可用值、效果与范围事实。普通检查、测试和构建必须拒绝未完成代码，不得发布成功缓存。填补占位后重跑受影响示例。
- 比较接口与效果差异。扩大 `from` 或删除 `from`、改变布局、改变分配行为、收紧授权后必须复查实际使用者，并要求更新 `Zeno.api`。仅私有函数体变化时保留无关项。单线程、多线程、冷缓存、热缓存的诊断逐项一致。
- 对越界、部分初始化、`?`、提前返回、循环退出、析构、任务取消和 C 边界执行正反验证。损坏缓存、版本不符、跨目标对象和缺失来源必须安全失效。
- 按 [性能验收](PERFORMANCE.md) 收集计时、磁盘与运行数据。构建成功、组件测试通过和性能达标分别报告。
