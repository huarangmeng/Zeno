# `lib/zeno/runtime/` AI 指南（纯 Zeno 宿主运行时 `runtime`）

`lib/zeno/runtime/` 是第四个内建包（`runtime`）中的纯 Zeno 宿主运行时库（`Zeno.toml`：`name = "runtime"`, `kind = "library"`, `profile = "hosted"`, `panic.strategy = "trap"`, `trust.ffi = true`, `trust.rawMemory = true`）。含 `src/sys/` 平台适配层，通过 `core.raw` 与 `trust extern "C"` 直调 OS 系统库，导出 `runtime.<mod>.<name>` C ABI 符号，**零 C++ 源码、零 `libc++`/`libstdc++` 依赖**。支持目标：`aarch64-apple-darwin`、`x86_64-unknown-linux-gnu`、`x86_64-pc-windows-gnu`、`x86_64-pc-windows-msvc`。

## 1. 分层：顶层宿主模块 + `sys/` 适配层

顶层模块只保留输入校验、协议策略与宿主 ABI 导出；所有 OS 差异集中在 `src/sys/*.zn`：

| 文件 | 职责 |
| --- | --- | --- |
| `src/alloc.zn` | `runtime.alloc.{allocate,deallocate,reallocate,allocatePages,deallocatePages}`（底层由 `sys.mem` 管理堆分配和页映射） |
| `src/panic.zn` | `runtime.panic.{abort,trap,oomAbort,oomTrap,captureStack}`（诊断和帧缓冲使用栈存储，平台能力由 `sys.panic` 提供） |
| `src/thread.zn` | `runtime.thread.{spawn,join,detach}`（不透明句柄，底层走 `sys.thread`） |
| `src/sync.zn` | `runtime.sync.{mutex*,condvar*,once*,atomicU64*}`（底层走 `sys.sync`；`onceCallNoArg` 通过 `sys/callback.zn` 适配零参 C 回调） |
| `src/task.zn` | `runtime.task.{runtimeCreate,runtimeRelease,spawn,spawnBlocking,spawnLocal,wake,cancel,wait,isCompleted,registerWaiter,release,currentTask,currentCancelled,currentScheduler}`（双 worker 池、tagged 无锁 worker 队列与批量窃取、idle 唤醒/有限自旋、节点 slab、持久 WakeSlot 句柄表与代际 token、分片 bucket 节点级阻塞等待与等待记录池、无锁完成通知与任务内调度器查询） |
| `src/io.zn` | `runtime.io.{bufferFree,readStdin,writeStdout,writeStderr,fileOpen,fileCreate,fileRead,fileWrite,fileFlush,fileClose}` |
| `src/fs.zn` | `runtime.fs.{readAll,writeAll,writeAtomic,createDir,tempDir,createDirAll,removeFile,removeDirAll,rename,exists,metadata,canonicalize,readDir,dirListFree}` |
| `src/env.zn` | `runtime.env.{init,argc,argvAt,getVar,currentDir}` |
| `src/proc.zn` | `runtime.proc.{exit,processId,run,resultFree}` |
| `src/time.zn` | `runtime.time.{monotonicNanos,wallUnixSecs}` |

`src/sys/` 内部模块（包内 `pkg` 可见，不新增公开 API）：

| 文件 | 职责 |
| --- | --- |
| `sys/types.zn` | 共享 `@Layout(C)` ABI 视图与缓冲区（`RuntimeBytes`、`RuntimeHostBuffer`、`RuntimeFileMetadata`、`RuntimeProcCommand/Result` 等） |
| `sys/status.zn` | 宿主状态码常量（0–11） |
| `sys/util.zn` | UTF-8 校验、C/C 宽字符串长度、HostBuffer 追加/增长/空存储 |
| `sys/mem.zn` | `malloc`/`free`/`realloc` 、匿名虚拟内存映射与 HostBuffer 释放 |
| `sys/error.zn` | 平台 errno / `GetLastError` 读取与统一状态码映射 |
| `sys/time.zn` | POSIX `clock_gettime` / Windows QPC + FILETIME |
| `sys/cpath.zn` / `sys/wide.zn` | POSIX C 字符串 / Windows UTF-16 路径编码（栈缓冲快路径 + 长路径堆回退） |
| `sys/io.zn` | 文件打开/创建/读写/刷盘/关闭、标准输入读取、stdout/stderr 写入 |
| `sys/fs.zn` | 读全文件/写全文件/原子替换/目录树/重命名/存在/元数据/规范化/readDir 排序 |
| `sys/env.zn` | 进程参数、环境变量、当前目录、进程 ID |
| `sys/proc.zn` | POSIX `fork`/`execve`/`poll`；Windows `CreateProcessW` + 管道读取线程、PATH 搜索、环境块、命令行转义 |
| `sys/thread.zn` | POSIX `pthread`；Windows `CreateThread` + 记录/引用计数 + TLS |
| `sys/sync.zn` | POSIX `pthread_mutex/cond`；Windows `SRWLOCK` + `CONDITION_VARIABLE` + 所有权检查；共享 `Once` |
| `sys/panic.zn` | stderr 直写、捕获栈帧、查询 POSIX 加载器符号与 `abort` |

## 2. 关键实现模式与高危坑

1. **禁止依赖高层容器/宿主库**：运行时本体只依赖 `core.ffi`、`core.mem`、`core.raw` 与 `trust extern "C"` 系统调用；`Zeno.toml` 设 `panic.strategy = "trap"`。
2. **宿主 ABI 符号名严格为 `runtime.<mod>.<name>`**：宿主 I/O、文件系统与环境入口均使用直接 C 签名（显式指针与长度参数）并同时写 `@Export("runtime.<mod>.<name>")` 和 `@Abi(C)`；不再保留按值传递 `RuntimeBytes` 的旧入口。`tests/runtime/include/host_os.h` 用内联包装为 C 调用方展开视图。`tests/runtime/run_smoke.sh` 检查预期导出符号完整且无旧前缀残留。
3. **平台分支只用 `@Os(...)` 编译期选择**：`sys/` 内同一函数/结构体/常量可用 `@Os(Darwin)` / `@Os(Linux)` / `@Os(Windows)` 提供同名实现；编译器在名字解析前过滤不匹配声明，**禁止运行期 `uname`/`dlopen` 探测**，热路径直接调用 libc/Win32。跨模块导入只能按模块导入或导入全平台均存在的成员；平台专属 helper 需在调用方模块内声明或提供同签名桩（`sys/wide.zn` / `sys/cpath.zn`）。
4. **回调调用约定**：Zeno 的 `fun` 值调用使用闭包槽约定，不能直接对 C 回调裸指针做 `fn(ctx)` 调用；统一通过 `sys/callback.zn` 的 `CallbackSlot`/`CallbackPair` 动态派发槽按 `(context, args...)` 调用 `CFunction` 风格的裸 C 回调（`sys/thread.zn`、`sys/sync.zn` once 均使用该模式）。
5. **性能边界**：路径 API 在 `sys` 层使用 256B/260 字符栈缓冲快路径，超长才堆分配；POSIX 错误映射与 EINTR 重试、Windows `GetLastError` 映射、`readDir` 排序均在 `sys` 层一次完成；顶层模块不做重复的 C 字符串复制与平台探测。
6. **Apple Silicon 变参 C ABI 陷阱**：macOS ARM64 的 C 变参通过栈传递，`sys/io.zn` 的 `cOpenDarwin` 和 `sys/proc.zn` 的 `cPosixFcntlDarwin` 通过 6 个填充参数将文件创建模式或描述符操作参数放到栈槽。
7. **Windows ABI 细节**：
   - `STARTUPINFOW`（104B）/`PROCESS_INFORMATION`（24B）/`WIN32_FILE_ATTRIBUTE_DATA`（36B）/`WIN32_FIND_DATAW`（592B，`cFileName` 偏移 44）用字节偏移或 `@Layout(C)` 字段精确对齐，不依赖宿主 `struct` 推导。
   - Win32 `HANDLE` 以 `U64` 传输；互斥量/条件变量槽固定 64B（`SRWLOCK` 8B 在偏移 0，owner/waiter 计数在偏移 16）；线程记录用引用计数管理 owner 与线程双所有权，`detachSelf` 通过 TLS 定位当前记录。
   - 符号名保持 `runtime.*` 含点号；COFF/MSVC 与 MinGW GNU 目标均由 `clang` 直出对象。
8. **底层地址计算一律使用回绕运算**：指针地址算术必须使用 `+%`/`-%`/`*%`；`panic` 路径禁止堆分配。
9. **四方同步**：修改任何 `@Layout(C)` 结构体字段、导出符号签名或 `@May` 接口效果时，必须同步更新：
   - `lib/zeno/std/src/*.zn` 的直接 `use runtime.*` 调用与 `runtime.sys.types` 共享类型；
   - `compiler/src/llvm/state.zn` 与 `compiler/src/llvm/{runtimeAbi,shimsCollections}.zn`（后端从 runtime 接口 HIR 生成 declare）；
   - `tests/runtime/include/*.h`（`ZENO_RUNTIME_ASM("runtime.*")`）与 `tests/runtime/run_smoke.sh`。

## 3. 构建与验证命令

```sh
# 1. 快速重编纯 Zeno 运行时并跑符号门禁 + 烟雾测试
scripts/dev_verify.sh --with-runtime --no-self

# 2. 手动单独编译纯 Zeno 运行时为静态库并校验（本地默认 -O0；发布优化时显式加 --release）
out/bootstrap/zeno build lib/zeno/runtime --emit llvm-ir -o out/dev/runtime.ll
out/bootstrap/zeno build lib/zeno/runtime --emit obj -o out/dev/runtime.o
rm -f out/dev/libzeno-runtime.a && ar rcs out/dev/libzeno-runtime.a out/dev/runtime.o
tests/runtime/run_smoke.sh out/dev/libzeno-runtime.a

# 2.5 运行 runtime 包级黑盒测试（tests/）
out/bootstrap/zeno test lib/zeno/runtime

# 3. 完整纯 Zeno 双不动点验证（产出 out/bootstrap/zeno 与 out/bootstrap/libzeno-runtime.a）
scripts/verify_bootstrap.sh

# 4. Windows 目标类型检查/IR 编译（跨平台时设置三元组）
ZENO_HOST_TRIPLE=x86_64-pc-windows-gnu out/bootstrap/zeno check lib/zeno/runtime
ZENO_HOST_TRIPLE=x86_64-pc-windows-msvc out/bootstrap/zeno check lib/zeno/runtime
```

CI：`.github/workflows/ci.yml` 包含 Linux 使用预置种子执行双不动点自举 + 89 项回归（成功后刷新种子缓存）、Windows GNU 原生重建/自测/89 项及 4 套运行时烟雾测试，并附带 MSVC 目标对象编译门禁。
