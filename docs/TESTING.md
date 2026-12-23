# 测试与准入

## 当前测试矩阵

- **日常快速自验证**（[dev_verify.sh](../scripts/dev_verify.sh)）：默认以 `-O0` 单趟构建 `out/dev/zeno`，反向 `check compiler` 并运行 `zeno test compiler`（编译器全部 46 项内置 `example` 单元测试）；显式 `--release` 时改用 `-Oz` 构建优化产物。
- **运行时 ABI 烟雾测试**（[tests/runtime/run_smoke.sh](../tests/runtime/run_smoke.sh)）：校验 `libzeno-runtime.a` 完整导出预期的 `runtime.<mod>.<name>` 符号，并编译运行烟雾测试（分配器与 panic/OOM、同步与任务、宿主 OS）。
- **原生 C 互操作**（[tests/ffi/run_smoke.sh](../tests/ffi/run_smoke.sh)）：用 C 调用 Zeno 导出，也从 Zeno 调回 C，验证指针传递的内联数组布局和窄整数调用约定；双不动点门禁执行此测试。
- **规格与示例测试**（[scripts/run_spec_tests.py](../scripts/run_spec_tests.py)）：驱动 `zeno` 运行 [tests/spec](../tests/spec)、五套原生包测试与 [examples](../examples)。规格及示例的数量由脚本按当前源码发现，以当次报告为准。
- **包级测试**（`zeno test <pkg>`）：自动运行目标包 `src/` 中的白盒 `example` 与同级 `tests/**/*.zn` 黑盒集成测试；`core`/`alloc`/`std`/`runtime` 的测试位于各自 `tests/` 目录，`compiler` 当前以内置 46 项白盒 `example` 为主。
- **跨平台 CI**（[.github/workflows/ci.yml](../.github/workflows/ci.yml)）：`ubuntu-24.04` 通过预置 Linux 种子（Actions 变量 `ZENO_SEED_URL` 的 tar.gz，或已缓存的 `zeno-linux-x86_64-seed-*`）执行完整双不动点与全量回归，成功后刷新种子缓存并交叉产出 Windows GNU 种子做 MSVC 对象编译门禁；`windows-latest`（MSYS2/MinGW-w64）原生重建运行时与编译器、运行编译器自测、全量规格/包测试/示例与 Windows 运行时符号+烟雾测试。

- **双不动点门禁**（[verify_bootstrap.sh](../scripts/verify_bootstrap.sh)）：默认以 `-O0` 构建各代以加快本地验证；显式 `--release` 时改用 `-Oz` 构建并发布优化产物或种子。复验运行时与编译器的 LLVM IR 字节一致、零 C++ 动态库依赖、运行时 ABI、[C ABI 烟雾测试](../tests/ffi/run_smoke.sh)、编译器自测与[真实构建及增量回归](../scripts/test_build_pipeline.py)。完整门禁还要求两代编译器分别通过全量规格、包测试与示例，并比较规格诊断的字节一致性。通过后发布 `out/bootstrap/zeno` 与 `out/bootstrap/libzeno-runtime.a`。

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

- 将 [示例](../examples) 作为独立程序或库检查。运行 `hello.zn` 和 `example`，验证 UTF-8 前缀、主题继承、禁用样式、错误传播与转换、词法分析器视图和整数溢出检查。在 Dev 和 Release 比较输出及资源释放顺序。
- 延期特性的示例以同行的 `expected-error[E....]` 标注预期诊断。规格驱动要求 `zeno check` 通过，并要求 `zeno test` 在标注位置报告相应的延期诊断。
- 以同一未完成函数请求草稿和普通检查。草稿报告预期类型、可用值、效果与范围事实。普通检查、测试和构建必须拒绝未完成代码，不得发布成功缓存。填补占位后重跑受影响示例。
- 比较接口与效果差异。扩大 `from` 或删除 `from`、改变布局、改变分配行为、收紧授权后必须复查实际使用者，并要求更新 `Zeno.api`。仅私有函数体变化时保留无关项。单线程、多线程、冷缓存、热缓存的诊断逐项一致。
- 对越界、部分初始化、`?`、提前返回、循环退出、析构、任务取消和 C 边界执行正反验证。损坏缓存、版本不符、跨目标对象和缺失来源必须安全失效。
- 按 [性能验收](PERFORMANCE.md) 收集计时、磁盘与运行数据。构建成功、组件测试通过和性能达标分别报告。
