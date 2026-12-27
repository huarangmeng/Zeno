# `lib/zeno/runtime/` 宿主运行时

`runtime` 是纯 Zeno 实现的宿主运行时库，为编译产物和 `std` 提供跨操作系统的底层能力。它不依赖 C++ 运行库，通过系统调用与 C ABI 直接对接宿主环境。

## 分层设计

- **顶层能力模块**：按领域提供分配器、panic/OOM、线程与同步、任务调度与 Reactor/定时器、控制台与文件 IO、网络套接字与系统 DNS、文件系统、环境变量、子进程、时钟、随机数和信号等接口；对外以 `runtime.<mod>.<name>` 导出稳定 C ABI，并声明接口效果。
- **平台门面 `sys/` 与抽象层 `sys/pal/`**：
  - `sys/<domain>.zn` 是跨平台稳定门面与共享辅助（如 `heap.zn`、`fsCommon.zn`、`procCommon.zn`、`status.zn`、`types.zn`、`util.zn`），每个领域门面只通过两条条件 `@Os(...) use` 选择后端实现，不包含平台分支和项级 `@Os(...)`。
  - `sys/pal/contract.zn` 以 `pkg interface <Domain>Backend` 静态约定各领域后端必须实现的完整方法集，防止新增平台能力时遗漏某一操作系统。
  - `sys/pal/posix/`（文件头 `@!Os(Darwin, Linux)`）实现 POSIX 共享逻辑、`cpath.zn` 与 `PosixAbi` 契约（`abiContract.zn` / `abiTypes.zn` / `abi.zn`）；Darwin 与 Linux 的结构体偏移、错误码和系统调用差异集中隔离在 `sys/pal/darwin/abi.zn`（`@!Os(Darwin)`）和 `sys/pal/linux/abi.zn`（`@!Os(Linux)`）。
  - `sys/pal/windows/`（文件头 `@!Os(Windows)`）实现完整的 Win32 后端与 UTF-16 编码辅助（`wide.zn`），不再在 POSIX/Windows 之间保留跨平台空桩。
- **共享 ABI 视图**：`sys` 中定义跨语言的结构布局和缓冲区协议，供 `std` 及 C 测试头文件共同引用。

本包行为优先在 `tests/` 回归，例如 `zeno test lib/zeno/runtime --filter tests.poll.`。修改实现后先重编并链接当前运行时。跨模块范围见[测试指南](../../../docs/reference/TESTING.md)。

## 设计原则

- 运行时本体只依赖 `core` 的底层原语与系统调用，不引入高层容器或宿主库；panic 路径不依赖堆分配。
- 顶层模块负责参数校验、资源所有权和对外契约，平台实现细节留在 `sys/`，避免重复的字符串复制与平台判断。
- 与 C 交互的函数使用明确的指针/长度签名，跨调用保持稳定的内存布局；需要回调宿主时通过统一适配机制转为 Zeno 可调用形式。
- 运行时导出符号、结构布局和接口效果是编译器、`std` 与外部 C 调用方共享的契约；修改时要同步核对声明生成、库调用方和 ABI 测试。

行为测试与包测试位于 `tests/`；C ABI 符号和跨语言烟雾测试位于根目录 `tests/runtime/`。
