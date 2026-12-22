# 核心库和 API 设计

## 可见性与成本

`core` 提供不依赖操作系统和堆的值、操作与接口。`alloc` 提供拥有容器，`std` 提供宿主 IO、同步和调度。内建声明见 [lib/zeno](../lib/zeno)。可见类型不自动带入实现代码或运行时。`std` 仅对 hosted 开放。

固定预导入包括基础类型、`Copy`、`Send`、`Sync`、`Escapable`、`Eq`、`Ord`、`Hash`、`Clone`、`Format`、`Iterator`、`ErrorFrom`、调用能力 `Fn`、`MutFn`、`OnceFn`、`Option`、`Some`、`None`、`Result`、`Ok`、`Err`、`Array`、`Table`、`Slice`、`MutSlice`、`Text`、`Bytes`、`MutBytes`、`panic`。提供 `alloc` 的目标另有 `String`、`Vec`、`Buffer`、`Box` 和 `Shared`。其他名字显式 `use`。预导入是编译器解析的固定身份，内建声明之间无需互相导入这些项。

| 数据 | 只读视图 | 可写视图 | 可增长拥有者 | 固定存储 |
| --- | --- | --- | --- | --- |
| 元素 | `Slice<T>` | `MutSlice<T>` | `Vec<T, A>` | `Array<T, N>` |
| 字节 | `Bytes` 即 `Slice<U8>` | `MutBytes` 即 `MutSlice<U8>` | `Buffer` 即 `Vec<U8>` | `Array<U8, N>` |
| UTF-8 | `Text` | 不提供 | `String` | 只读字符串字面量提供静态存储 |
| 单个值 | `-> T from ...`（借用返回） | `-> mut T from ...`（可写借用返回） | `Box<T>` / `Shared<T>` | 值本身 |
| 状态到值 | `table[.State]` | `table[.State] = v`（可写位置） | `Map<K, V>`（`find` + `at`/`atMut`） | `Table<K, V>` 用于封闭键集 |

- `len()` 和 `capacity()` 是方法，都标有 `@Pure @NoPanic @Total`，可以出现在契约和事实中。切片长度用元素计，文本长度用字节计，类型均为 `USize`。`view()` 与 `viewMut()` 借用已有存储，`MutSlice.splitAt(move self, mid)` 消费并拆分为两段互不重叠的可写切片。`Text.dropFirst(n)` 从字节偏移开始取后缀，`Text.slice(start, end)` 取字节区间，二者的 `@Requires` 要求不越界且落在字符边界。`startsWith(prefix)` 的 `@Ensures` 给出这两项事实。
- `Vec`、`Slice`、`MutSlice` 对 `T: Copy` 提供 `get(i) -> Option<T>`，对任意元素类型提供 `@Requires(i < self.len())` 的 `at(i) -> T from self`、`atMut(i) -> mut T from self` 及下标 `a[i]`（越界 panic，经事实系统证明时消除检查）。`Bytes.readU16Le(i)` 与 `readU16Be(i)` 的前置条件是 `i + 2 <= self.len()`，能证明时不做运行期检查，不要求自然对齐。`Array` 字面量从预期元素类型和元素数获得类型。
- 拥有容器默认唯一，扩容会失效所有指向该存储的视图与借用。`String<A>` 以 `Vec<U8, A>` 为存储，是纯 Zeno 泛型实现（UTF-8 校验、扩容、追加、截断、`intoBytes`、`FormatSink` 等均直接基于标准库代码；`pushFormat` 的基础类型格式化保留最小编译器桥）。`Map` 与 `Set` 在标准库中是纯 Zeno 泛型实现：稠密数组保存键/值，哈希表使用每 8 槽打包的 control word（7-bit 指纹、EMPTY/DELETED 标记与 SWAR 并行字节匹配）、7/8 负载上限、tombstone 与 32-bit dense 索引；所有键查找走零分配 `KeyView`。`pop`、`removeAt` 和 `replaceAt` 转交所有权。`Map.insert` 消费键和值并交回被替换的值。`Map<K, V>` 的查找接受任何实现 `KeyView<K>` 的类型，`Map<String, V>` 可以直接用 `Text` 查找，不需要为查找分配：对 `V: Copy` 提供便捷 `get(key) -> Option<V>`；对任意 `V` 提供两步接口 `find(key) -> Option<MapSlot>`（保证 `hasSlot(slot)`）配 `at(slot) -> V from self`、`atMut(slot) -> mut V from self`、`keyAt(slot) -> K from self`，一次哈希即可原地读写且可在 `@NoPanic` 下静态证明。`Map` 不提供键下标 `map[key]`。`clone` 只在元素可复制或实现 `Clone` 时可用。
- 容器的分配器是类型参数，默认为 `GlobalAllocator`。`In` 形式的构造器按值接收分配器句柄并保存在容器中。默认分配关闭时须使用显式形式。容量乘法和增长检查溢出。`tryReserve` 失败保留原内容并返回 `AllocError`，普通分配失败按 [清单](MANIFEST.md) 处置。区域分配器的句柄是视图，见 [安全](SAFETY.md)。
- `Box` 独占一个对象，`Shared` 显式克隆共享。原子计数的最后一次释放只销毁一次对象。共享不隐含可写。`Box<T>`、`Shared<T>` 与 `MutexGuard<T>` 支持字段和方法自动投影到内部 `.value`（`Box` 和 `MutexGuard` 按 `let`/`var` 决定只读或可写，`Shared` 始终只读），整体赋值与显式区分使用 `.value`；`Box.intoInner`、`Shared.strongCount` 与 `MutexGuard.unlock` 为关联函数以避免遮蔽内部方法，`Shared.clone()` 优先于投影。
- `Format` 把值写入 `FormatSink`，字符串插值按顺序调用它；`Debug` 用于 `{value:debug}`。`String.fromFormat(value)` 把任何 `Format` 值收集为拥有的文本。`Format.format` 以泛型参数接收 `FormatSink`，效果按实际写入目标透明结算。基础类型、`Text` 和 `String` 实现 `Format`，`@Derive(Debug)` 生成 `Debug`。
- `ErrorFrom<E>` 声明 `fun fromError(move error: E) -> Self`，供 `?` 转换错误类型。
- `Iterator` 声明关联类型 `type Item` 与 `fun next(mut self) -> Option<Self.Item>`，用于按值迭代（范围、视图切片、`Map.slots()` 与消费迭代）。内建容器同时支持 `for item in items`、`for mut item in mut items`、`for (k, v) in map`、`for (k, mut v) in mut map` 位置遍历。共享视图类型的迭代器按继承规则返回元素，不锁住迭代器本身。

## 标准库核心能力分层

内建库提供覆盖词法/语法分析、TOML/JSON 处理、确定性摘要、文件与进程操作以及线程并发的最小完备能力集合（声明见 [lib/zeno](../lib/zeno)）：

| 层级 | 模块 | 核心能力 | 典型用途 |
| --- | --- | --- | --- |
| `core` | `mem` | `sizeOf`/`alignOf`/`offsetOf`、`swap`、`replace`、`Interior<T>` | 在不留空洞的前提下移出字段、底层布局计算 |
| `core` | `slice` / `char` | `Text` UTF-8 校验与检索（`fromUtf8`/`find`/`trim`/`lines`/`split`/`chars`/`byteAt`）、`Char` ASCII 分类与编码、`parseI64`/`parseU64`/`parseU64Radix`/`parseF64`、`Slice.splitAt`、`MutSlice.sort`/`sortBy`/`copyFromSlice`、`Bytes` 16/32/64 位整型读取 | 词法分析、字面量解析、确定性诊断排序、二进制缓存解码 |
| `core` | `hash` | `Sha256`、`Digest32` | 跨平台一致的 `Zeno.lock` / 源码指纹 / 共享缓存键 |
| `core` | `option` / `result` / `format` | `okOr`/`map`/`andThen`/`unwrapOr`/`ok`/`err`、`FormatSink`/`Format`/`Debug` | 错误传播、零中间分配输出 JSON 诊断与 LLVM IR |
| `alloc` | `vec` / `string` / `map` / `set` / `box` / `shared` | `Vec`（`at`/`atMut`/`get`/`append`/`sort`/`sortBy`/`clear`/`truncate`）、`Buffer`（`writeU16Le`/`writeU32Le`/`writeU64Le`）、`String`（`withCapacity`/`pushChar`/`pushFormat`/`fromUtf8`/`intoBytes`）、`Map`（`find`/`at`/`atMut`/`keyAt`/`slots`/`swapValues`/`get`）、`Set`（`contains`/`insert`/`remove`/`take`）、`Box`/`Shared` | AST/HIR/MIR 符号表、IR 文本拼装、二进制缓存序列化 |
| `std` | `io` | 同步 `print`/`println`/`eprint`/`eprintln`、`Reader`/`Writer`、同步 `File`、`IoError`（含 `UnexpectedEof`/`LineTooLong`） | 向 `stderr` 输出诊断、向 `stdout` 输出 JSON 协议、文件流读写 |
| `std` | `buffered` | 纯 Zeno `BufReader`（`fillBuf` 零拷贝、`consume`、`readExact`、带 `maxBytes` 上限的 UTF-8 `readLine`、`intoInner`）、`BufWriter`（批量写、`writeAll`、`flush`、`intoInner`）、`ByteCursor`（实现 `Reader`/`Writer`/`FormatSink` 的内存读写游标）、`copy` | 批量读写降低系统调用、网络协议解析与序列化的零 IO 单测 |
| `std` | `fs` / `path` | `readToString`/`readBytes`/`writeText`/`writeBytes`/`writeAtomic`、`createDirAll`/`rename`/`removeFile`/`exists`/`metadata`/`canonicalize`/`readDir`（稳定字典序）、`PathBuf` | 源码与清单加载、模块路径规范化、`Zeno.lock`/`Zeno.api`/缓存原子发布 |
| `std` | `env` / `process` | `env.args`/`var`/`currentDir`、`process.exit`、`Command`（`arg`/`args`/`env`/`currentDir`/`status`/`output`） | CLI 参数解析、环境变量配置、调用 `clang`/链接器与执行示例测试 |
| `std` | `time` | `Duration`、`Instant`、`SystemTime` | `--timings` 阶段计时、共享缓存 14 天过期淘汰 |
| `std` | `thread` / `sync` | `Mutex`/`MutexGuard`、`Condvar`、`Once`（不捕获变量的 C 回调）、`Atomic<U64>`；泛型 `Thread.spawn`/`join` 仍为声明 | 同步与共享状态保护 |
| `std` | `os` | `Handle.fromFile`、`closeChecked`、`closeBestEffort` | 转移文件句柄所有权；两种关闭方式都消费句柄 |

编译器当前使用同步 IO + 显式线程并行，`std.task` 的异步状态机降级按 [CLI 契约](CLI_CONTRACT.md) 以 `E9001` 显式门控。

## 主题 API

[theme.zn](../examples/theme.zn) 完整定义了按钮的四种状态、浅色主题和品牌主题。在应用中将该文件放在 `src/ui/theme.zn`，调用者只依赖主题、状态和查询函数。

```zeno
use app.ui.theme.{brandTheme, ButtonState, styleFor}

fun pressedColor() -> U32 {
    return styleFor(brandTheme, .Pressed).background
}
```

`Table<K, V>` 的键限定为无载荷枚举，按声明顺序内联存放每个成员对应的一个值。构造时从预期类型确定枚举，键写成员短名 `.Normal`。没有基值时每个成员恰好出现一次。`..base` 先提供全部默认值，覆盖项不能重复，未知键和缺项均报错。增加枚举成员需复查所有穷尽构造与匹配。合法键查询无需哈希、堆分配或失败分支。`V` 可复制时表可复制。

主题由调用者传入。示例使用 `U32` 保存 RGB 颜色，`U16` 保存圆角。品牌主题只改三个背景色，禁用样式及圆角继承默认值。常量构造在编译期完成，运行期切换主题只需换传入的值。组件也能在局部传入独立主题，无需全局可变注册表。

## 内建声明约定

内建包由发行清单固定身份。无函数体的声明、空的不透明类型和能力实现由编译器或运行时提供，不能通过用户包名伪造。无函数体声明的效果摘要随发行包提供，与普通函数的推导结果同等使用。基础类型的 `Eq`、`Ord`、`Hash`、`Format`、`Debug` 和运算符接口实现由编译器提供。元组和 `Array` 在全部成分满足时自动实现 `Eq`、`Ord`、`Hash`。`Option<T>`、`Result<T, E>` 和 `Array<T, N>` 的复制能力和视图性分别由全部载荷或元素决定。`Slice` 和 `Text` 的复制保留来源，`MutSlice`、`mut view struct` 和守卫视图不可复制。`Fn<S>`、`MutFn<S>`、`OnceFn<S>` 的参数是函数类型，如 `OnceFn<fun() -> T>`。闭包是否可跨线程单独验证。
