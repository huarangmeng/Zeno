# `lib/zeno/` 内建标准库与运行时

`lib/zeno/` 是编译器自动发现并随语言发行的内建库集合，按运行环境能力分为四层：

| 包 | 定位 | 依赖 | 子指南 |
| --- | --- | --- | --- |
| `core` | 无堆、无宿主的核心抽象、视图类型与底层原语 | 无 | [core/AGENTS.md](core/AGENTS.md) |
| `runtime` | 纯 Zeno 宿主运行时，向编译产物与 `std` 提供 C ABI | `core` | [runtime/AGENTS.md](runtime/AGENTS.md) |
| `alloc` | 使用显式分配器的拥有型容器与文本/JSON 值 | `core` | [alloc/AGENTS.md](alloc/AGENTS.md) |
| `std` | 面向宿主程序的标准库：IO、文件系统、进程、时间、同步与任务 | `core` + `alloc` + `runtime` | [std/AGENTS.md](std/AGENTS.md) |

标准库日常以所属包的单元测试为入口；涉及共享实现或契约时覆盖下游调用方。验证命令和扩大范围的条件统一见[测试指南](../../docs/reference/TESTING.md)。

## 设计原则

- **纯库实现与编译器原语分离**：大部分功能由普通 Zeno 代码实现；`core` 中的内存、裸指针、FFI 等声明由编译器直接降级，修改这些声明必须同时核对后端。
- **接口携带契约**：效果、前置/后置条件和标记接口（`@May`、`@NoAlloc`、`@NoPanic`、`@Requires`、`@Ensures` 等）不仅是文档，也是调用方效果检查和证明器的输入。
- **预导入由编译器固定**：`Option`、`Result`、`Array`、`Table`、切片/文本以及常用接口具有固定身份；新增内建类型需要编译器与库共同参与。
- **运行时是 ABI 边界**：`runtime` 用 `runtime.<mod>.<name>` 导出宿主能力，`std` 直接使用这些接口和共享的 C 布局类型；宿主能力变化时，库实现、编译器声明生成和 C ABI 测试要同步更新。
- **错误与所有权清晰**：失败操作返回错误或保持原状态，拥有型数据按作用域析构，视图的生命周期受来源约束。

语言层面的标准库行为见 [reference/STDLIB.md](../../docs/reference/STDLIB.md)，并发与异步模型见 [reference/CONCURRENCY.md](../../docs/reference/CONCURRENCY.md)。
