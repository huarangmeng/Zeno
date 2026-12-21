# 自举路线与实现边界

## 当前构建

顶层 CMake 在 POSIX 主机上构建 C++20 组件。需要 CMake 3.25 及以上、Threads，测试使用 Clang 21 校验 C 绑定与 LLVM IR。若系统默认 Clang 版本不同，显式传入可执行文件。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DZENO_LLVM_CLANG=/path/to/clang-21
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

`-DBUILD_TESTING=OFF` 只构建静态库。独立运行时还可用 `sh runtime/stage0/tests/run_smoke.sh` 检查 ABI 与失败路径，见 [运行时说明](../runtime/stage0/README.md)。

| 目标 | 可运行范围 |
| --- | --- |
| `zeno-stage0-core` | 结构化 AST 图、类型与部分语义检查、HIR、MIR、部分编译期求值、特化、并行调度、增量存储、C 绑定与桥接、LLVM 降低 |
| `zeno-stage0-runtime-hosted` | 原生分配、集合存储、终止、线程、同步和任务原语 |
| `zeno-stage0-runtime-freestanding` | 独立 trap 入口 |

当前没有读取 `.zn` 的前端、包驱动、`zeno` 可执行文件或自举编译器。组件测试手工构造结构化输入。效果检查覆盖分配和 panic 的部分传播，CTFE 检查编译期可调用标记，缓存验证键、摘要、产物和基础诊断。完整来源证明、其他契约、缓存预算、源码工具和端到端性能仍待实现。内建声明及 [规格样本](../tests/spec) 不参与 CTest。

现有组件按 v0.2 的结构化输入编写：编译期可调用性以内部 `Const` 标记表示，对应 v0.3 的 `const fun`；整数运算、效果上界、视图分类、默认来源、`Interior<T>`、函数类型和 `Future` 尚未接入。源码前端接入时按 v0.3 语法降低到这些节点，并补齐缺失的语义。

## 接入顺序

1. 按 [语法](GRAMMAR.md) 构建源码前端和位置跟踪。解析模块、可见性、签名、注解、示例和占位符。只用结构化节点接入组件，错误恢复保留后续完整声明。
2. 连接 [语义验证](SAFETY.md) 与 [契约](CONTRACTS.md)。覆盖视图分类与默认来源、`from` 跨调用传播、所有权、失败清理、静态表、透明效果与封闭世界接口、事实系统、整数检查和编译期限制。用正反样本验证诊断和草稿协议。
3. 接入清单、包图、增量查询和命令行，先完成 `check`、`Zeno.api` 比对与可复核的上下文查询，再接 Dev、Release 和测试。async 状态机降低可在其后接入，之前报告 E9001。验证强制缓存失效、预算与冷暖构建一致性。
4. 编译内建声明与应用示例，按实际需求选择原生符号。核对 C 互操作、目标布局和代码尺寸。根据 [测试计划](TESTING.md) 对每个目标单独验收。
5. 用 Zeno 实现下一阶段工具链。以相同源码、工具链配置和目标连续构建两代，比较公开接口、诊断、可执行行为与可复现产物，解释全部差异后才能替代引导工具链。
