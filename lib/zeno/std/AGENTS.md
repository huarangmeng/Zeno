# `lib/zeno/std/` AI 指南（宿主标准库 `std`）

`std`（`Zeno.toml`：`profile = "hosted"`, `dependencies.alloc = "builtin"`, `allocator.default = true`, `panic.strategy = "abort"`, `trust.ffi = true`, `trust.threadSafety = true`）仅对 `hosted` 目标开放，提供同步 IO、文件系统、路径、环境、子进程、时间、线程、同步原语与任务运行时。

## 模块清单（11 个 `.zn` 文件）

| 文件 | 实现形态 | 核心导出与后端映射 |
| --- | --- | --- |
| `src/path.zn` | **纯 Zeno**（~355 行，23 个实现） | `PathBuf`（纯词法 `/` 路径拼接、规范化、父目录与扩展名操作，不访问文件系统） |
| `src/buffered.zn` | **纯 Zeno**（~680 行，零运行时改动） | `BufReader<R: Reader>`（`fillBuf` 零拷贝、`consume`、`readExact`、带上限的 `readLine`、`intoInner`）、`BufWriter<W: Writer>`（缓冲写、`writeAll`、`flush`、`intoInner`）、`ByteCursor`（实现 `Reader`/`Writer`/`FormatSink` 的内存游标）、`copyAll` |
| `src/io.zn` | 纯声明 | `Reader`/`Writer`、`print`/`println`/`eprint`/`eprintln`、`File`/`Stdin`/`IoError`（含 `UnexpectedEof`、`LineTooLong`） → `llvm/shimsHost.zn::buildIoShim` → `runtime/src/io.zn` |
| `src/fs.zn` | 纯声明 | `readToString`/`readBytes`/`writeText`/`writeBytes`/`writeAtomic`/`createDirAll`/`readDir`（稳定字典序）/`metadata`/`canonicalize`/`DirEntry` → `buildFsShim` → `runtime/src/fs.zn` |
| `src/env.zn` | 纯声明 | `args`/`var`/`currentDir` → `buildEnvShim` → `runtime/src/env.zn` |
| `src/process.zn` | 混合（1 实现 + 8 声明） | `exit`、`Command`、`Output`、`ExitStatus` → `buildCommandShim` → `runtime/src/proc.zn` |
| `src/time.zn` | 混合（4 实现 + 4 声明） | `Duration`、`Instant`、`SystemTime` → `buildMiscHostShim` → `runtime/src/time.zn` |
| `src/thread.zn` | 纯声明 | `Thread`、`ThreadHandle<T>`、`ThreadError` → `buildMiscHostShim` → `runtime/src/thread.zn` |
| `src/sync.zn` | 纯声明 | `Mutex<T>`、`MutexGuard<T>`（守卫视图，自动投影到 `.value`，禁止跨 `await` 或逃逸）、`Atomic<T>` → `shimsRaw.zn` / `shimsHost.zn` → `runtime/src/sync.zn` |
| `src/task.zn` | 纯声明 | `Runtime`、`Task<T>`、`TaskGroup`、`isCancellationRequested` → `runtime/src/task.zn`（注：`async/await` 状态机降级当前为 staged `E9001`） |
| `src/os.zn` | 纯声明 | 底层 OS `Handle`、`closeChecked`/`closeBestEffort` |

## 修改注意点

1. **宿主能力受 `Zeno.toml` 与效果系统约束**：`std` 仅在 `profile = "hosted"` 可用；`io`/`fs`/`process`/`env` 调用携带 `IO` 效果，禁止在 `@Pure` 函数中直接调用。
2. **`MutexGuard<T>` 的特殊语言语义**：编译器在 `resolve/symbols.zn`、`sema/types.zn` 与 `sema/context.zn` 中将其标记为 `HirBuiltinTypeRole.MutexGuard`（`Guard` 视图，禁止逃逸与跨 `await`），修改其签名需核对语义层。
3. **新增宿主声明同步**：除 `path.zn` 等纯 Zeno 实现外，修改无体函数签名须同步 `compiler/src/llvm/shimsHost.zn` 与 `runtime/src/*.zn`。
4. **快速测试**：`out/bootstrap/zeno test lib/zeno/std`（覆盖同级 `tests/` 下的 `pathBuf.zn`、`timeProcess.zn`、`buffered.zn`）或 `python3 scripts/run_spec_tests.py --compiler out/bootstrap/zeno --category package-tests --filter std`。
