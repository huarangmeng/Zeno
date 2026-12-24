# `lib/zeno/std/` AI 指南（宿主标准库 `std`）

`std`（`Zeno.toml`：`profile = "hosted"`, `dependencies.alloc = "builtin"`, `dependencies.runtime = "builtin"`, `allocator.default = true`, `panic.strategy = "abort"`, `trust.ffi = true`, `trust.threadSafety = true`）仅对 `hosted` 目标开放，提供同步 IO、文件系统、路径、环境、子进程、时间、线程、同步原语与任务运行时；宿主能力通过直接 `use runtime.*` 调用并使用 `runtime.sys.types` 共享 `@Layout(C)` 类型。

## 模块清单（14 个 `.zn` 文件）

| 文件 | 实现形态 | 核心导出与后端映射 |
| --- | --- | --- |
| `src/path.zn` | **纯 Zeno**（~355 行，23 个实现） | `PathBuf`（纯词法 `/` 路径拼接、规范化、父目录与扩展名操作，不访问文件系统） |
| `src/buffered.zn` | **纯 Zeno**（~680 行，零运行时改动） | `BufReader<R: Reader>`（`fillBuf` 零拷贝、`consume`、`readExact`、带上限的 `readLine`、`intoInner`）、`BufWriter<W: Writer>`（缓冲写、`writeAll`、`flush`、`intoInner`）、`ByteCursor`（实现 `Reader`/`Writer`/`FormatSink` 的内存游标）、`copy` |
| `src/io.zn` | 标准库实现 + C ABI | 提供 `File`、控制台打印和 `Stdin.readBlocking`（实现 `Reader`）；`Stdin.read` 为纯 Zeno `async fun`，通过 `std.task.offload` 把阻塞宿主读提交到当前执行器的阻塞池 |
| `src/fs.zn` | 标准库实现 + C ABI | 库内统一转换宿主错误、验证 UTF-8 并构造目录项；文件系统调用复用现有运行时 ABI；`createDir` 原子独占创建目录，`walkDir`/`WalkDir` 提供确定性深度优先递归遍历，符号链接不跟随 |
| `src/temp.zn` | 纯 Zeno + `std.fs`/`std.process` | `TempDir` RAII 临时目录（`create`/`createIn`/`path`/`close`，析构尽力递归清理）；宿主临时根由运行时提供，`prefix` 校验为单个路径组件，名称包含 PID/时间/进程内序号并通过独占 `createDir` 重试 |
| `src/env.zn` | 标准库实现 + C ABI | `args`/`var`/`currentDir` 复用运行时宿主调用，在库内处理 UTF-8 与缓冲区所有权 |
| `src/process.zn` | 标准库实现 + C ABI | `Command` 拥有参数、工作目录与环境覆盖，通过 `runtime.proc.run` 执行；`processId` 调用 `runtime.proc.processId`，`exit` 调用 `runtime.proc.exit` |
| `src/time.zn` | 标准库实现 + C ABI | `Duration` 在库内计算，`Instant` 和 `SystemTime` 分别调用运行时单调时钟和墙钟 |
| `src/thread.zn` | 纯 Zeno + 运行时 ABI | `Thread.spawn` / `ThreadHandle.join` 使用宿主分配器与 `runtime.thread.spawn`/`join`，在 Zeno 层管理作业上下文与结果生命周期。 |
| `src/sync.zn` | 混合 | `Mutex`、`MutexGuard`、`Condvar` 在 Zeno 层通过 `runtime.sync.*` 直接调用实现；`MutexGuard` 析构由后端生成。`Once.call` 直接调用 `runtime.sync.onceCallNoArg`（零参回调经 `runtime.sys.callback` 适配）。`Atomic<U64>`、`AtomicBool`、`AtomicU32`、`AtomicUsize` 是编译器内建原子类型并降级为顺序一致的原子指令；`AtomicBool` 为单字节存储，`AtomicU32`/`AtomicUsize` 为 4/8 字节存储。 |
| `src/task.zn` | 混合 | 单一任务模型；`Executor`/`Task`/`Scope`/自由函数 `spawn`/`offload` 由纯 Zeno 实现（双 worker 池、单次分配 `TaskCell`、每任务原子状态、非泛型 `ScopeCompletionState` + chunked slot arena + 无锁 MPSC 完成队列、静默点复用、安全代际 Waker token 的 waiter 注册、任务内当前调度器解析），并调用 `runtime.task.*` 导出接口。 |
| `src/os.zn` | 标准库实现 | `Handle.fromFile` 转移文件句柄所有权；`closeChecked` 和 `closeBestEffort` 均消费句柄。 |
| `src/json.zn` | **纯 Zeno** | `JsonEventReader<R: Reader>`（复用 `core.json.JsonByteLexer`/`JsonStructureParser` 的增量事件流、`skipValue`、绝对行列位置与 `JsonStreamEvent`）、`JsonReader<R: Reader>`（在同一事件流上构建 DOM，支持空白分隔的 JSON Lines）、`readJson`/`readJsonWith`、泛型 `JsonEncode` 的 `writeJson`/`writeJsonWith`（经 `BufWriter` 流式输出并交还原 writer）与 `JsonIoError`。 |
| `src/test.zn` | **纯 Zeno** | 黑盒测试可选断言 `fail`/`assertTrue`/`assertFalse`/`assertEq`/`assertNe`/`assertApproxEq`（快路径零分配，失败时经 `Debug` 格式化并 panic）与生成测试 harness 使用的 `pkg` 级区间选择辅助 `harnessShouldRun`（经 `core.raw.entryArgc/entryArgv` 零分配解析 `--zeno-test-start=`/`--zeno-test-end=`）。测试模式下 `zeno test` 为合成的 `tests` 包注入隐式 `std` 别名，因此 `tests/**` 可直接 `use std.test`。 |

## 修改注意点

1. **宿主能力受 `Zeno.toml` 与效果系统约束**：`std` 仅在 `profile = "hosted"` 可用；`io`/`fs`/`process`/`env` 调用携带 `IO` 效果，禁止在 `@Pure` 函数中直接调用。
2. **`MutexGuard<T>` 的特殊语言语义**：编译器在 `resolve/symbols.zn`、`sema/types.zn` 与 `sema/context.zn` 中将其标记为 `HirBuiltinTypeRole.MutexGuard`（`Guard` 视图，禁止逃逸与跨 `await`），修改其签名需核对语义层。
3. **宿主调用同步**：`std` 直接 `use runtime.*`（无本地 host extern 声明）；修改 `runtime.<mod>.<name>` 签名时须同步 `lib/zeno/runtime/src/*.zn`（含 `@May` 接口效果）与 `lib/zeno/std/src/*.zn`。
4. **快速测试**：`out/bootstrap/zeno test lib/zeno/std`（覆盖同级 `tests/` 下的 `pathBuf.zn`、`timeProcess.zn`、`buffered.zn`、`fsWalkTemp.zn`）或 `python3 scripts/run_spec_tests.py --compiler out/bootstrap/zeno --category package-tests --filter std`。
