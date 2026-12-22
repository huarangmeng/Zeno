# `runtime/` AI 指南（纯 Zeno 宿主运行时 `zenoRuntime`）

`runtime/` 是正式的纯 Zeno 宿主运行时库（`Zeno.toml`：`name = "zenoRuntime"`, `kind = "library"`, `profile = "hosted"`, `panic.strategy = "trap"`, `trust.ffi = true`, `trust.rawMemory = true`）。全量 14 个 `.zn` 文件（~9,649 行）通过 `core.raw` 与 `trust extern "C"` 直调 OS 系统库，导出 **106 个** `runtime.<mod>.<name>` C ABI 符号，**零 C++ 源码、零 `libc++`/`libstdc++` 依赖**。

## 1. 模块与 106 导出符号分布

| 文件 | 行数 | 导出符号数 | 导出前缀与职责 |
| --- | --- | --- | --- |
| `src/alloc.zn` | ~138 | 3 | `runtime.alloc.{allocate,deallocate,reallocate}`（对齐头包装 `malloc`/`free`，支持任意 2 的幂超对齐） |
| `src/panic.zn` | ~257 | 4 | `runtime.panic.{abort,trap,oomAbort,oomTrap}`（零分配直写 stderr + `backtrace` + `abort`/`trapNow`） |
| `src/thread.zn` | ~117 | 3 | `runtime.thread.{spawn,join,detach}`（基于 `pthread_t` 的不透明线程句柄） |
| `src/vec.zn` | ~630 | 8 | `runtime.alloc.collectionDefault` + `runtime.vec.{init,initDefault,reserve,tryReserve,push,cloneBytes,drop}` |
| `src/string.zn` | ~520 | 7 | `runtime.string.{init,initDefault,reserve,tryReserve,push,cloneBytes,drop}` |
| `src/map.zn` | ~2059 | 18 | 开放寻址哈希表与集合：`runtime.map.*`（9）+ `runtime.set.*`（9） |
| `src/box.zn` | ~333 | 4 | `runtime.box.{initCopy,initCopyDefault,cloneBytes,drop}` |
| `src/sync.zn` | ~692 | 21 | `runtime.sync.{mutex*,condvar*,once*,atomicU64*}`（互斥量/条件变量/Once/64 位原子） |
| `src/task.zn` | ~531 | 7 | `runtime.task.{spawn,join,joinTimeout,cancel,detach,cancelRequested,cancellationPoint}` |
| `src/io.zn` | ~596 | 9 | `runtime.io.{bufferFree,writeStdout,writeStderr,fileOpen,fileCreate,fileRead,fileWrite,fileFlush,fileClose}` |
| `src/fs.zn` | ~1621 | 12 | `runtime.fs.{readAll,writeAll,writeAtomic,createDirAll,removeFile,removeDirAll,rename,exists,metadata,canonicalize,readDir,dirListFree}` |
| `src/env.zn` | ~459 | 5 | `runtime.env.{init,argc,argvAt,getVar,currentDir}` |
| `src/proc.zn` | ~1496 | 3 | `runtime.proc.{exit,run,resultFree}`（`PATH` 搜索、环境覆写、并发排空 stdout/stderr） |
| `src/time.zn` | ~200 | 2 | `runtime.time.{monotonicNanos,wallUnixSecs}` |

## 2. 关键实现模式与高危坑

1. **禁止依赖高层容器/宿主库**：运行时本体负责给 `alloc`/`std` 提供底层符号，只依赖 `core.ffi`、`core.mem`、`core.raw` 与 `trust extern "C"` 系统调用；`Zeno.toml` 设 `panic.strategy = "trap"`。
2. **绝不残留 `zeno_stage0_*` 符号**：所有对外 C ABI 导出必须使用 `@Export("runtime.<mod>.<name>")` + `@Abi(C)`；`tests/runtime/run_smoke.sh` 会严格检查 `nm` 输出中无任何 `zeno_stage0_*` 残留且 106 符号一个不少。
3. **无条件编译下的 macOS / Linux 跨平台适配**：
   - `env.zn`/`fs.zn`/`io.zn`/`proc.zn`/`time.zn` 在运行期通过 `uname` + `dlopen`/`dlsym` + `static` 缓存探测 Darwin 与 Linux 差异（`errno` 指针函数、`stat`/`dirent` 字段偏移、`O_*` 标志位、`clock_gettime` 常量）。
   - **Apple Silicon (`aarch64-apple-darwin`) 变参 C 函数 ABI 陷阱**：macOS ARM64 上 C 变参参数通过栈而非寄存器 `x2..x7` 传递，例如 `fs.zn` 中 `cFcntlDarwin` 显式声明 6 个填充参数 `pad0..pad5` 以把 `argument` 推到栈槽；调用 `open`/`fcntl`/`ioctl` 等变参 libc 函数时务必注意该约定！
   - **pthread 结构体尺寸对齐**：`sync.zn` 与 `task.zn` 为 `pthread_mutex_t`/`pthread_cond_t` 预留 64 字节对齐槽，以同时覆盖 macOS（64B）与 Linux（40B）。
4. **C 分配器回调调用技巧（`CallbackSlot`）**：`vec.zn`/`string.zn`/`map.zn`/`box.zn` 通过 `CallbackSlot` + `CallbackPair` 构造一次性虚表分派对象，使 `CollectionAllocator` 中的 `CFunction` 回调按 `(context, ...)` 正确传递首参。
5. **底层地址计算一律使用回绕运算**：`alloc.zn`/`panic.zn`/`vec.zn`/`map.zn` 等指针地址算术必须使用 `+%`/`-%`/`*%`，禁止普通算术意外触发溢出检查导致递归 panic；`panic.zn` 路径**绝对禁止堆分配**。
6. **四方同步**：修改任何 `@Layout(C)` 结构体字段或导出符号签名时，必须同步更新：
   - `compiler/src/llvm/state.zn` 与 `compiler/src/llvm/{runtimeAbi,shimsCollections,shimsHost}.zn`；
   - `tests/runtime/include/*.h`（C 头文件通过 `ZENO_RUNTIME_ASM("runtime.*")` 绑定真实符号）与 `tests/runtime/run_smoke.sh`。

## 3. 构建与验证命令

```sh
# 1. 快速重编纯 Zeno 运行时并跑 106 符号门禁 + 4/4 烟雾测试
scripts/dev_verify.sh --with-runtime --no-self

# 2. 手动单独编译纯 Zeno 运行时为静态库并校验
out/bootstrap/zeno build runtime --release --emit llvm-ir -o out/dev/runtime.ll
out/bootstrap/zeno build runtime --release --emit obj -o out/dev/runtime.o
rm -f out/dev/libzeno-runtime.a && ar rcs out/dev/libzeno-runtime.a out/dev/runtime.o
tests/runtime/run_smoke.sh out/dev/libzeno-runtime.a

# 2.5 运行 runtime 包级黑盒测试（tests/hostRuntime.zn）
out/bootstrap/zeno test runtime

# 3. 完整纯 Zeno 双不动点验证（产出 out/bootstrap/zeno 与 out/bootstrap/libzeno-runtime.a）
scripts/verify_bootstrap.sh
```
