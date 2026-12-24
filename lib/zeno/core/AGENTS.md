# `lib/zeno/core/` AI 指南（无堆无宿主核心库 `core`）

`core`（`Zeno.toml`：`profile = "freestanding"`, `allocator.default = false`, `panic.strategy = "trap"`, `trust.threadSafety = true`）提供不依赖操作系统和堆分配的基础抽象、视图切片、纯算法与底层原语。

## 模块职责

| 文件 | 实现形态 | 核心导出与职责 |
| --- | --- | --- |
| `src/traits.zn` | 声明为主 | `Copy`/`Send`/`Sync`/`Escapable` 标记接口；`Eq`/`Ord`/`Ordering`/`Hash`/`Clone`/`Iterator`/`ErrorFrom`/运算符接口 |
| `src/option.zn` | 纯 Zeno | `Option<T>`（Prelude，`?` 传播、`map`/`andThen`/`okOr`/`unwrapOr`） |
| `src/result.zn` | 纯 Zeno | `Result<T, E>`（Prelude，`?` + `ErrorFrom` 转换、`ok`/`err`/`map`） |
| `src/slice.zn` | 混合（38 实现 + 20 声明） | `Array<T, const N>`、`Table<K, V>`、`Slice<T>`、`MutSlice<T>`、`Text`、`Bytes`/`MutBytes`（UTF-8 校验、检索、切分、排序、字节端序读取） |
| `src/char.zn` | 纯 Zeno（少量声明） | `Char` Unicode/ASCII 分类编码；零分配数值解析 `parseI64`/`parseU64`/`parseU64Radix`/`parseUSize`/`parseF64` |
| `src/hash.zn` | 纯 Zeno | 零分配 FIPS 180-4 `Sha256`、`Digest32`，以及具名非加密算法 `Fnv1a64` 与 `Wyhash64`（标准参考向量） |
| `src/hex.zn` | 纯 Zeno（零分配） | `HexError`、`hex.encode`/`decode`/`encodedLength`/`decodedLength`/`nibble`，输出小写 hex，解码接受大小写 |
| `src/base64.zn` | 纯 Zeno（零分配） | `Base64Error`、标准 base64 `encode`/`decode`/`encodedLength`/`decodedCapacity`，严格校验长度、字符与 `=` 填充 |
| `src/format.zn` | 纯声明 | `FormatSink`、`Format`（字符串插值 `{x}`）、`Debug`（`{x:debug}`） |
| `src/json.zn` | 纯 Zeno（零分配） | `JsonNumber`（`Int`/`Uint`/`Float` 规范形式、最短往返浮点输出）、`JsonError`/`JsonPosition`、增量 `JsonByteLexer`（唯一词法状态机，驱动完整/流式解析与绝对位置）、`JsonStructureParser`/`JsonEvent` 结构事件状态机、`JsonLexer` 完整文本拉取封装、`JsonSink`/`JsonWriter` 流式写入器与 `writeJsonString`/`writeJsonNumber` 原语 |
| `src/alloc.zn` | 纯 Zeno + 运行时 ABI | 分配契约和句柄；`GlobalAllocator` 校验布局后调用运行时；`ArenaAllocator` 管理固定区域，`ArenaRef` 以原子游标分配 |
| `src/mem.zn` | 纯声明（编译器降级） | `sizeOf`/`alignOf`/`offsetOf`、`swap`/`replace`、`CachePadded<T>`、`Interior<T>` |
| `src/panic.zn` | 纯声明 | `panic`/`oom` 入口与 `PanicInfo`/`SourceLocation`/`StackFrame`/`StackFrames` |
| `src/ffi.zn` | 纯声明 | `CPointer<T>`/`CConstPointer<T>`/`CFunction<S>`/`CArray<T, N>`/`CStr`/`CHandle<T>`/`CBuffer<T>`/`CErrorCode` |
| `src/future.zn` | 混合 | 执行器无关异步轮询原语：`Future<T>`、`Poll<T>`、`Context`、`Waker`（`wake` 直接唤醒对应任务节点并入队） |
| `src/raw.zn` | 纯声明（编译器原语 + bootstrap extern） | 供 `lib/zeno/runtime/` 使用的裸指针算术/读写/拷贝、切片/文本原始构造、`addressOfMut`、`entryArgc`/`entryArgv`、`trapNow`、64 位原子原语与 `runtime.env.init` bootstrap 绑定 |

## 修改注意点

1. **`freestanding` 铁律**：禁止隐式堆分配以及依赖 `alloc` 或 `std`。显式调用 `GlobalAllocator` 的产物需要链接分配器运行时。
2. **`core.raw` 改动**：`src/raw.zn` 的所有函数均在 `compiler/src/llvm/shimsRaw.zn` 与 `compiler/src/llvm/terminators.zn` 中直接降级为 LLVM 指令，增删函数必须同步后端，且注意不要破坏 `lib/zeno/runtime/` 对这些原语的调用。
3. **契约驱动优化与安全**：`slice.zn` 中 `len()`、`startsWith`、`dropFirst`、`at`/`atMut` 的 `@Requires`/`@Ensures` 被 `compiler/src/sema/effects.zn` 直接用于证明不越界与 `@NoPanic`。
4. **快速测试**：`out/bootstrap/zeno test lib/zeno/core`（覆盖同级 `tests/` 下的 `charParse.zn`、`sha256.zn`、`encoding.zn`、`hashAlgorithms.zn`、`textSlice.zn`、`sliceSort.zn`）或 `python3 scripts/run_spec_tests.py --compiler out/bootstrap/zeno --category package-tests --filter core`。
