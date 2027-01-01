# Zeno 整体设计

Zeno 用一套语言规则描述值、资源和外部能力；编译器负责验证这些规则，标准库与宿主运行时负责兑现边界上的承诺。这组文档说明各部分为什么这样划分，以及改变某一层会影响谁。精确语法、参数、ABI 和操作步骤见[规范与手册](reference/README.md)。

| 设计 | 要回答的问题 |
| --- | --- |
| [语言与安全](LANGUAGE.md) | 如何让调用者仅凭接口判断值的来源、权限、成本与边界，同时避免复杂度回流？ |
| [标准库与运行时](STDLIB.md) | 无宿主代码、分配、异步任务与平台服务在哪里分界？ |
| [编译器](COMPILER_ARCHITECTURE.md) | 如何在复用工作的同时保持冷构建和热构建的结果一致？ |
| [包与交付](PACKAGE.md) | 谁可以导入谁，如何把同一接口交付到不同目标？ |
| [验证与性能](VERIFICATION.md) | 哪些证据能支持语言、ABI、确定性与性能承诺？ |
| [Benchmark 库](BENCHMARK_DESIGN.md) | 如何将可复现的操作转换为可信的性能比较？ |
| [语义工具与 AI](AI_UNDERSTANDING.md) | 编辑前后的判断怎么与真实编译使用同一份语义？ |
| [形式化验证](FORMAL_VERIFICATION.md) | 怎样为一个具体性质提供可跨模块复用的证明？ |

形式化验证由编译器确定性规则、`compiler/verify` 深度验证编排与零 `trust` 证书内核 `compiler/verifyKernel` 共同实现，详见[形式化验证规范](reference/FORMAL_VERIFICATION.md)与[形式化验证架构](reference/FORMAL_VERIFICATION_ARCHITECTURE.md)。Benchmark 统计比较和部分 AI 语义工具能力仍含演进设计。

## 定位与有意取舍

无 GC、编译期内存安全与零开销抽象天然会与其他现代系统语言在底层机制上趋同（如能力分层、`Option`/`Result`、静态泛型与显式 `dyn`）。Zeno 的差异化不在于标新立异的语法，而在于**接口承载的完整承诺**与**刻意克制的概念预算**：

- **接口即契约**：签名与 `Zeno.api` 同时界定所有权、返回来源、效果边界（`Alloc`/`IO`/`Block`/`Panic`/`State`）及可机检事实（`requires`/`ensures`），让编译期检查和人机协作都不必靠阅读实现去猜测约束。
- **值语义优先，拒绝复杂度回流**：刻意不引入通用单值引用类型、显式生命周期参数、通用宏或地址固定（pinning）；遇到复杂借用形态时优先调整库惯用法，而不是在语言侧堆叠等价复杂度的特例。详见[语言与安全](LANGUAGE.md#设计边界与刻意不做)与[设计冻结护栏](reference/DESIGN_AUDIT.md#演进边界与反复杂度回流护栏)。

## 从一个真实改动看各层如何协作

假设要让 `Vec` 追加元素更快。改动位于 `alloc`，所以生产实现只能使用它声明的能力；如果已有视图还在使用，扩容不能使它悄悄悬空。编译器负责检查这条借用规则，包测试负责验证成功与分配失败时元素仍归谁，基准才负责判断哪一段操作变快了。同一个问题由三种证据回答：语言能接受、行为没有变、性能确实改善。三者互不替代。

从仓库根目录使用兼容的 Zeno 工具链，可以分别执行：

```sh
zeno test lib/zeno/alloc --filter tests.vec.
zeno benchmark check lib/zeno/alloc
```

第一条运行向量行为测试；第二条只检查基准源码和依赖，**不会输出耗时**。要了解为什么测试能使用宿主服务而生产库仍可 freestanding，读[包与交付](PACKAGE.md)；想判断一份时间报告能说明什么，读[Benchmark 库](BENCHMARK_DESIGN.md)。
