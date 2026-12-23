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
- 向量、切片和数组按元素比较。判等要求长度相同且对应元素相等；排序取第一个不同元素的顺序，共同前缀相等时较短的序列在前。比较使用元素的 `Eq` 或 `Ord`，不比较元素的内存表示。浮点 `cmp` 和排序将 NaN 放在数值之后，所有 NaN 排序等价；标量浮点运算符仍遵循 IEEE 的无序比较规则。
- `Array`、切片、`Vec` 与 `Text` 的整数下标在访问前校验范围；`Text` 下标读取单个字节，创建子文本则额外检查 UTF-8 字符边界。`Table` 使用对应枚举类型的键，判等和排序均按键的声明顺序比较各键对应的值。值类型满足 `Eq` 或 `Ord` 时，表也满足对应约束，并提供 `eq` / `ne` 或 `cmp` 方法。
- 拥有容器默认唯一，扩容会失效所有指向该存储的视图与借用。`String<A>` 以 `Vec<U8, A>` 为存储，是纯 Zeno 泛型实现（UTF-8 校验、扩容、追加、截断、`intoBytes`、`FormatSink` 等均直接基于标准库代码）。`Map` 与 `Set` 在标准库中是纯 Zeno 泛型实现：稠密数组保存键/值，哈希表使用每 8 槽打包的 control word（7-bit 指纹、EMPTY/DELETED 标记与 SWAR 并行字节匹配）、7/8 负载上限、tombstone 与 32-bit dense 索引；所有键查找走零分配 `KeyView`。`pop`、`removeAt` 和 `replaceAt` 转交所有权。`Map.insert` 消费键和值并交回被替换的值。`Map<K, V>` 的查找接受任何实现 `KeyView<K>` 的类型，`Map<String, V>` 可以直接用 `Text` 查找，不需要为查找分配：对 `V: Copy` 提供便捷 `get(key) -> Option<V>`；对任意 `V` 提供两步接口 `find(key) -> Option<MapSlot>`（保证 `hasSlot(slot)`）配 `at(slot) -> V from self`、`atMut(slot) -> mut V from self`、`keyAt(slot) -> K from self`，一次哈希即可原地读写；槽位访问还会核对容器身份和结构代际，拒绝错误容器的槽位与已失效的槽位。当前槽位访问带有 `Panic` 效果。`Map` 不提供键下标 `map[key]`。`clone` 只在元素可复制或实现 `Clone` 时可用。
- 容器的分配器是类型参数，默认为 `GlobalAllocator`。`In` 形式的构造器按值接收分配器句柄并保存在容器中。默认分配关闭时须使用显式形式。容量乘法和增长检查溢出。`tryReserve` 失败保留原内容并返回 `AllocError`，普通分配失败按 [清单](MANIFEST.md) 处置。区域分配器的句柄是视图，见 [安全](SAFETY.md)。
- `core.alloc.GlobalAllocator.allocate(layout)` 可显式申请对齐的未初始化内存，也接受零字节布局。对齐为零或不是二的幂时返回 `InvalidLayout`；计入块头和对齐填充后的字节数溢出时返回 `TooLarge`；底层无法满足可表示的请求时返回 `OutOfMemory`。`Allocation.address()` 返回块地址；调用方可通过原分配器和原布局消费该句柄，全局分配也会随句柄析构释放。
- `ArenaAllocator.withCapacity` 创建固定容量区域。`ArenaRef.allocate` 按实际地址对齐请求；对齐填充计入容量，失败不消耗空间，单次释放不回收空间。零字节请求占用一个字节；区域析构时一次性释放全部空间，分配所得地址随之失效。
- `PageAllocator` 为每块分配保留独立的匿名虚拟内存映射，适用于大块或高对齐请求。`Allocation` 析构时释放映射；布局校验与 `GlobalAllocator` 相同。
- `Vec<T, A>` 直接使用传入的分配器。扩容失败时 `tryReserve` 保留原内容和容量；零大小元素不需要分配存储。`Vec.truncate` 和 `clear` 从末尾析构移除的元素，保留底层容量。`Vec.append` 转移来源向量中的元素，并通过来源分配器释放其存储。`Vec.clone` 和 `String.clone` 在原分配器中创建独立存储。
- `String.truncate(n)` 最多保留 `n` 字节。若截断点落在 UTF-8 字符内部，则回退到该字符之前。
- `String.fromFormat` 和 `String.pushFormat` 正常返回时保证格式化完整；格式化器或输出端失败时 panic。需要恢复时使用 `String.tryFromFormat` 或 `String.tryPushFormat`，它们返回原错误。字符串输出端扩容失败报告 `FormatError.SinkFailed`。追加失败会先恢复原文本，已分配的容量可以保留。直接向一般 `FormatSink` 写入没有回滚保证。
- 基础类型的 `Format` 实现通过 `FormatSink` 写入文本，`Char` 写入字符本身。整数与浮点转换使用栈缓冲区。有限浮点数采用 C 数字区域设置和最近偶数舍入下的 `%.17g` 格式；次正规数通过整数运算处理，即使调用方开启次正规数清零也能保留其值。非有限值固定写成 `nan`、`inf` 或 `-inf`，不执行浮点运算；`parseF64` 只接受有限值。格式化保留调用方的数字区域设置、舍入模式和浮点异常标志；`parseF64` 不依赖调用方的舍入模式。
- `Map` 和 `Set` 的稠密索引可表示最多 2³² 个元素；`tryReserve` 超过上限时在分配前返回 `AllocError.TooLarge`，保持现有条目可用。
- `Map` 和 `Set` 的自定义分配器须实现 `Allocator + Copy`。键值存储和哈希索引都使用传入的句柄；用 `ArenaRef` 创建的表不能逃逸对应的 arena。哈希索引容量不变时，在原存储中清理删除标记；扩容失败时，已有条目仍可查询。
- `Map.insert` 替换已有键的值、`Set.insert` 遇到重复元素时，容器不分配存储，即使已经达到当前容量的负载上限。
- `Map` 和 `Set` 用 `Eq.eq` 判定同类型的键是否相等；相等的键必须有相同的哈希值。异类型查找使用查询键的 `KeyView.matches`。
- `Map.shrinkToFit` 和 `Set.shrinkToFit` 同时收紧稠密数组与哈希索引；空表会把所有存储归还给分配器，非空表可能需要先申请较小的替换块。已归还的空间能否立即复用取决于分配器。
- `Map.tryShrinkToFit` 和 `Set.tryShrinkToFit` 在分配失败时返回 `AllocError`，已有条目仍可查询；部分存储可能已经收缩。
- `Box.newIn` 使用传入的分配器，`Box.tryNewIn` 将分配失败作为 `AllocError` 返回。析构先销毁内部值，再释放存储；`Box.intoInner` 只释放存储，把内部值交给调用方。
- `Shared.newIn` 和 `Shared.tryNewIn` 使用传入的分配器，把引用计数和内部值放在同一块存储中；只在最后一个持有者离开时析构内部值并归还存储。分配失败时，`tryNewIn` 返回 `AllocError` 并清理传入的值。
- `core.slice.validateUtf8(bytes)` 无分配地检查字节编码。`Text.fromUtf8` 校验后借用原字节切片；`String.fromUtf8` 使用同一校验并接管原缓冲区。`std.fs.readToString` 和 `readDir` 遇到无法表示为 UTF-8 的输入时返回 `IoError.InvalidUtf8`。
- `core.char.parseF64` 按最近值舍入到 binary64，正好居中时取偶数，保留零的符号。它接受舍入后的有限结果（含次正规数），并拒绝会舍入为无穷的输入；解析不需要堆分配。
- `Box` 独占一个对象，`Shared` 显式克隆共享。原子计数的最后一次释放只销毁一次对象。共享不隐含可写。`Box<T>`、`Shared<T>` 与 `MutexGuard<T>` 支持字段和方法自动投影到内部 `.value`（`Box` 和 `MutexGuard` 按 `let`/`var` 决定只读或可写，`Shared` 始终只读），整体赋值与显式区分使用 `.value`；`Box.intoInner`、`Shared.strongCount` 与 `MutexGuard.unlock` 为关联函数以避免遮蔽内部方法，`Shared.clone()` 优先于投影。
- `Format` 把值写入 `FormatSink`。`String.fromFormat(value)` 把 `Format` 值收集为拥有的文本，`String.pushFormat(value)` 将它追加到现有字符串。`Format.format` 和 `Debug.debug` 都以泛型参数接收 `FormatSink`，效果按实际写入目标结算。基础类型可直接调用这两个接口；`Text` 和 `String` 的调试输出带引号并转义引号、反斜杠和 ASCII 控制字符。显式的 `Debug` 实现可调用；调用 `@Derive(Debug)` 生成的方法在代码生成时报 `E9008`。含 `{value}` 或 `{value:debug}` 的模板可传给任意接受 `F: Format` 的函数，详见[字符串插值规范](SPEC.md#6-字符串插值)。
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
| `std` | `io` | 同步 `print`/`println`/`eprint`/`eprintln`（忽略写入错误）、`writeStdout`/`writeStderr`（直接写入文本并报告写入错误）、`Reader`/`Writer`、同步 `File`、`Stdin.readBlocking`（实现 `Reader`）、`IoError`（含 `UnexpectedEof`/`LineTooLong`） | 诊断和协议输出、文件流读写、读取终端或重定向的标准输入 |
| `std` | `buffered` | 纯 Zeno `BufReader`（`fillBuf` 零拷贝、`consume`、`readExact`、带 `maxBytes` 上限的 UTF-8 `readLine`、`intoInner`）、`BufWriter`（批量写、`writeAll`、`flush`、`intoInner`）、`ByteCursor`（实现 `Reader`/`Writer`/`FormatSink` 的内存读写游标）、`copy` | 批量读写降低系统调用、网络协议解析与序列化的零 IO 单测 |
| `std` | `fs` / `path` | `readToString`/`readBytes`/`writeText`/`writeBytes`/`writeAtomic`、`createDirAll`/`rename`/`removeFile`/`exists`/`tryExists`/`metadata`/`canonicalize`/`readDir`（稳定字典序）、`PathBuf` | 源码与清单加载、模块路径规范化、`Zeno.lock`/`Zeno.api`/缓存原子发布 |
| `std` | `env` / `process` | `env.args`/`tryArgs`/`var`/`tryVar`/`currentDir`；`tryArgs` 报告参数编码、读取或分配错误；`tryVar` 区分未设置、空值和查询错误；`process.exit`、`Command`（`arg`/`args`/`env`/`currentDir`/`status`/`output`）；`ProcessError` 区分无效输入、路径编码错误和宿主分配失败 | CLI 参数解析、环境变量配置、调用 `clang`/链接器与执行示例测试 |
| `std` | `time` | `Duration`、`Instant`、`SystemTime`；`tryNow` 和 `Instant.tryElapsed` 区分读取错误和有效零值，`now`、`elapsed` 保留零值回退 | `--timings` 阶段计时、共享缓存 14 天过期淘汰 |
| `std` | `thread` / `sync` | `Mutex`/`MutexGuard`、`Condvar`、`Once`（不捕获变量的 C 回调）、`Atomic<U64>`；泛型 `Thread.spawn`/`join` 在代码生成时报告 `E9005` | 同步与共享状态保护 |
| `std` | `os` | `Handle.fromFile`、`closeChecked`、`closeBestEffort` | 转移文件句柄所有权；两种关闭方式都消费句柄 |

`Vec.tryShrinkToFit` 将非零大小元素的容量缩到当前长度。需要分配替换存储而分配失败时，原有元素和容量不变。空向量会把存储交还分配器。

`File.write` 和 `BufWriter` 的 `Writer.write` 都可能短写，调用方可按返回的字节数继续提交剩余部分。`BufWriter.flush` 写入失败时仅保留尚未写出的字节。`File.writeAll` 和 `BufWriter.writeAll` 会循环写完，但出错时可能已有部分输入写出，不应直接重试整段。

`BufReader.tryWithCapacity` 和 `BufWriter.tryWithCapacity` 分配失败时返回 I/O 错误和原始流，调用方可以继续使用原始流或以较小容量重试。容量为零时按一字节处理。

`BufWriter.tryIntoInner` 在排空缓冲区失败时返回错误和原适配器，调用方可用它继续写出剩余字节。成功时返回底层 writer，不调用其 `flush`。

`BufReader.readLine` 返回 `IoError.LineTooLong` 时保留完整的已读前缀，调用方可以增大上限重试。跨缓冲区的长行可能扩大内部存储；格式无效的 UTF-8 行仍会被消费。

`BufReader.readExactWithProgress` 失败时返回 I/O 错误与已写入目标缓冲区的字节数。已读前缀已从流中消费，调用方可从输出缓冲区中尚未填充的位置继续。

`BufReader.copyTo` 将数据复制给 `Writer`，只消费目标已接受的字节，且不调用目标的 `flush`。失败时返回本次复制的进度；重试使用同一个缓冲读取器即可接续。普通 `copy` 的临时缓冲区无法在失败后取回。

`BufReader.tryIntoInner` 仅在没有尚未消费的缓冲数据时交出底层 reader；否则原样返回适配器，调用方可先消费预读数据。

`File.writeAllWithProgress` 和 `BufWriter.writeAllWithProgress` 失败时返回 I/O 错误与本次输入已接受的字节数，可从剩余后缀续写。若 `BufWriter` 排空先前缓冲的数据时失败，本次输入的进度为零。

`writeStdoutBytes` 和 `writeStderrBytes` 写入原始字节，失败时报告已写入的字节数。即使中断位置在 UTF-8 字符内部，也能传入剩余字节续写。

在 macOS 和 Linux 上，如果继承的非阻塞标准流暂时无法读写，会返回 `IoError.WouldBlock`。等待流就绪后再重试；输出流应从尚未写入的后缀继续。

macOS 上，Zeno 的 `Command` 会协调并发启动，避免其他 `Command` 在内部管道尚未设置关闭继承标记时创建子进程。宿主应用若通过 C 接口自行并发创建子进程，需自行限制描述符继承。

`std.task.isCancellationRequested()` 查询当前运行时任务的取消标记，普通线程中返回 `false`。查询不分配内存，可能短暂等待任务登记表的锁。当前 `Runtime` 的构造和调度、`Task` 的取消和分离、`TaskGroup` 的构造和调度等无实现操作在代码生成时报 `E9005`；异步函数和 `await` 报 `E9001`。这两类诊断都见 [CLI 契约](CLI_CONTRACT.md)。

`core.char.parseU64Radix` 接受运行时选定的进制，无需调用者先证明范围。空输入返回 `ParseIntError.Empty`；非空输入使用 2 至 36 以外的进制时返回 `ParseIntError.InvalidDigit`。

## 主题 API

[theme.zn](../examples/theme.zn) 完整定义了按钮的四种状态、浅色主题和品牌主题。在应用中将该文件放在 `src/ui/theme.zn`，调用者只依赖主题、状态和查询函数。

```zeno
use app.ui.theme.{brandTheme, ButtonState, styleFor}

fun pressedColor() -> U32 {
    return styleFor(brandTheme, .Pressed).background
}
```

`Table<K, V>` 的键限定为非空的无载荷枚举，按声明顺序内联存放每个成员对应的一个值。构造时从预期类型确定枚举，键写成员短名 `.Normal`。没有基值时每个成员恰好出现一次。`..base` 只求值一次，覆盖项不能重复，未知键和缺项均报错。`V` 可复制时表可复制；否则具名基值须用 `..move base` 转移所有权。保留的表项移入结果，被覆盖的表项析构；结果离开作用域时按声明的逆序释放所拥有的表项。增加枚举成员需复查所有穷尽构造与匹配。查询接受该表的键类型，无需哈希、堆分配或失败分支。

主题由调用者传入。示例使用 `U32` 保存 RGB 颜色，`U16` 保存圆角。品牌主题只改三个背景色，禁用样式及圆角继承默认值。常量构造在编译期完成，运行期切换主题只需换传入的值。组件也能在局部传入独立主题，无需全局可变注册表。

## 内建声明约定

内建包由发行清单固定身份。无函数体的声明、空的不透明类型和能力实现由编译器或运行时提供，不能通过用户包名伪造。无函数体声明的效果摘要随发行包提供，与普通函数的推导结果同等使用。基础类型的 `Eq`、`Ord`、`Hash` 和运算符接口实现由编译器提供；`Format` 和 `Debug` 的流式实现位于 `core.format`。元组和 `Array` 在全部成分满足时自动实现 `Eq`、`Ord`、`Hash`。`Option<T>`、`Result<T, E>` 和 `Array<T, N>` 的复制能力和视图性分别由全部载荷或元素决定。`Slice` 和 `Text` 的复制保留来源，`MutSlice`、`mut view struct` 和守卫视图不可复制。`Fn<S>`、`MutFn<S>`、`OnceFn<S>` 的参数是函数类型，如 `OnceFn<fun() -> T>`。闭包是否可跨线程单独验证。
