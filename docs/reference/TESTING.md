# 测试与准入

## 大工程冷、热 IR 对照

全量双代自举在默认编译器工程上额外运行 `scripts/test_compiler_incremental_ir.py`。跨代 IR 一致不能替代这个检查：同一个编译器从冷源码和热查询分片恢复函数时，分配 MIR 索引的顺序可能不同。

单独复测：`python3 scripts/test_compiler_incremental_ir.py --compiler /path/to/sdk/bin/zeno`。脚本复制工程到临时目录，连续替换等长诊断，每次分别使用原缓存和新的空缓存，在相同项目路径比较完整多单元 IR 清单，并运行两份程序核对诊断。对照包含脏单元以外的根单元及上游包，不删除用户缓存。使用独立自举编译器时，应按正常构建方式提供运行时目录。

## 标准库日常改动：按行为选测

从仓库根目录，用已有的仓库编译器和与当前源码兼容的宿主运行时执行 `zeno test`。例如，修改 `BitVec.truncate` 后先复现截断再增长的边界，再运行同一模块的其他用例：

```sh
out/dev/zeno test lib/zeno/alloc --filter tests.bitSet.bitVecTruncateThenRegrowClearsDiscardedBits --exact
out/dev/zeno test lib/zeno/alloc --filter tests.bitSet.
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

修改 runtime 后，在仓库根目录可只重建宿主 Dev 归档并运行相应模块，不必先自举编译器。例如（POSIX shell，需兼容的本地编译器、clang 和 ar）：

```sh
mkdir -p out/unit-runtime &&
out/dev/zeno build lib/zeno/runtime --emit obj -o out/unit-runtime/runtime.o &&
ar rcs out/unit-runtime/libzeno-runtime.a out/unit-runtime/runtime.o &&
ZENO_RUNTIME_DIR="$PWD/out/unit-runtime" out/dev/zeno test lib/zeno/runtime --filter tests.poll.
```

## 当前测试矩阵

- **日常快速自验证**（[dev_verify.sh](../../scripts/dev_verify.sh)）：默认以 `-O0` 单趟构建 `out/dev/zeno`，反向 `check compiler` 并运行 `zeno test compiler`（编译器全部内置 `example` 单元测试）；显式 `--release` 时改用 `-O3` + ThinLTO 构建优化产物。
- **运行时 ABI 烟雾测试**（[tests/runtime/run_smoke.sh](../../tests/runtime/run_smoke.sh)）：校验 `libzeno-runtime.a` 完整导出预期的 `runtime.<mod>.<name>` 符号，并编译运行烟雾测试（分配器与 panic/OOM、同步与任务、宿主 OS，以及扩展能力：随机数、高精度时钟、内存映射、扩展文件/IO/环境、TLS/读写锁/信号量/屏障、流式进程与信号）。
- **原生 C 互操作**（[tests/ffi/run_smoke.sh](../../tests/ffi/run_smoke.sh)）：用 C 调用 Zeno 导出，也从 Zeno 调回 C，验证指针传递的内联数组布局和窄整数调用约定；双不动点门禁执行此测试。
- **规格与示例测试**（[scripts/run_spec_tests.py](../../scripts/run_spec_tests.py)）：驱动 `zeno` 运行 [tests/spec](../../tests/spec)、五套原生包测试与 [examples](../../examples)。规格及示例的数量由脚本按当前源码发现，以当次报告为准。
- **包级测试**（`zeno test <pkg>`）：自动运行目标包 `src/` 中的白盒 `example` 与同级 `tests/**/*.zn` 黑盒集成测试；`core`/`alloc`/`std`/`runtime` 的测试位于各自 `tests/` 目录，`compiler` 当前以内置白盒 `example` 为主；`lib/zeno/std/tests/test.zn` 是 `std.test` 框架自身的黑盒测试。
- **跨平台 CI**（[工作流](../../.github/workflows/ci.yml)）：Linux x86_64、macOS arm64 与 Windows GNU 都从 GitHub 最新 Release 下载已校验的种子 SDK，并利用该种子编译当前源码后执行全量回归、SDK 搬迁和无源码库验收；Linux 额外执行 Windows MSVC 编译检查。三个平台全部通过后，仅当前 `master` 的发布作业会覆盖滚动种子 Release `sdk-seed` 的三个平台资产与 `SHA256SUMS`（不逐提交新建 Release）；历史版本可用 `--tag sdk-<完整提交 SHA>` 固定。完整双不动点门禁由 `bootstrap-fixed-point` 作业每日定时或手动 `workflow_dispatch`（`full_bootstrap=true`）运行。旧的 `bootstrap-seed` 仅用于首次迁移，不用于下载失败时兜底。

- **双不动点门禁**（[verify_bootstrap.sh](../../scripts/verify_bootstrap.sh)）：默认以 `-O0` 构建各代以加快本地验证；显式 `--release` 时改用 `-O3` + ThinLTO（链接运行时 `.bc`）构建并发布优化产物或种子。复验运行时与编译器的 LLVM IR 字节一致、零 C++ 动态库依赖、运行时 ABI、[C ABI 烟雾测试](../../tests/ffi/run_smoke.sh)、编译器自测与[真实构建及增量回归](../../scripts/test_build_pipeline.py)。通过后发布 `out/bootstrap/zeno`、`out/bootstrap/libzeno-runtime.a` 与 `out/bootstrap/libzeno-runtime.bc`。`--single-generation` 仅用种子编译当前源码一代并跳过双不动点复编，供 CI 快速验证使用。

## 单元测试框架

### 测试放置

| 位置 | 用途 | 约定 |
| --- | --- | --- |
| `<pkg>/src/**/*.zn` 的 `example` | 白盒单元测试：私有函数、内部不变量 | 保持少量、就近放置；`core`/`alloc` 等 freestanding 源码只使用内建 `expect`，不导入 `std.test`；生产构建与链接不包含 `example` |
| `<pkg>/tests/**/*.zn` | 黑盒单元测试（默认位置） | `zeno test <pkg>` 自动发现为独立 `tests` 包，仅可访问目标包 `pub` 接口；同目录可通过 `use tests.<mod>` 复用辅助模块；外部包放在 `[tests.dependencies]` |
| `<pkg>/benchmark/**/*.zn` | 黑盒基准模块 | `zeno check <pkg> --benchmark` 单独检查；可导入被测包、同单元模块和 `[benchmark.dependencies]` 中的包；不参与普通构建或测试 |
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
| `package-tests` | 对 `compiler`/`runtime`/`core`/`alloc`/`std` 五个包执行 `zeno test <pkg> --diagnostic-format json`，验证 `src/` 白盒 `example` 与同级 `tests/` 黑盒测试均通过 |

## 必须补齐的端到端检查

- 将 [示例](../../examples) 作为独立程序或库检查。运行 `hello.zn` 和 `example`，验证 UTF-8 前缀、主题继承、禁用样式、错误传播与转换、词法分析器视图和整数溢出检查。在 Dev 和 Release 比较输出及资源释放顺序。
- 延期特性的示例以同行的 `expected-error[E....]` 标注预期诊断。规格驱动要求 `zeno check` 通过，并要求 `zeno test` 在标注位置报告相应的延期诊断。
- 以同一未完成函数请求草稿和普通检查。草稿报告预期类型、可用值、效果与范围事实。普通检查、测试和构建必须拒绝未完成代码，不得发布成功缓存。填补占位后重跑受影响示例。
- 比较接口与效果差异。扩大 `from` 或删除 `from`、改变布局、改变分配行为、收紧授权后必须复查实际使用者，并要求更新 `Zeno.api`。仅私有函数体变化时保留无关项。单线程、多线程、冷缓存、热缓存的诊断逐项一致。
- 对越界、部分初始化、`?`、提前返回、循环退出、析构、任务取消和 C 边界执行正反验证。损坏缓存、版本不符、跨目标对象和缺失来源必须安全失效。
- 按 [性能验收](PERFORMANCE.md) 收集计时、磁盘与运行数据。构建成功、组件测试通过和性能达标分别报告。
