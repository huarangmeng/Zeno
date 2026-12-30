# 核心库和 API 设计

四层库的行为用例位于各包的 `tests/`。修改单个 API 时先补对应模块用例，按[测试指南](TESTING.md#标准库日常改动按行为选测)选择验证范围。

## 可见性与成本

`BufReader.readExactWithProgress` 在大块读取时可复用至多 64 KiB 的额外读取批量，分配失败则按原缓冲大小继续。普通 `fillBuf` 的读取批量保持不变。保留中转缓冲可以保证错误时输出中尚未成功读取的部分不被底层 reader 改写。

内存和流式 JSON 解析器只在读到首个成员时为数组或对象预留条目存储。`JsonObject.ensureMember(key)` 返回（索引，是否新建）；键不存在时追加一个 null 成员，已存在时保留值和顺序。与其他位置索引一样，删除成员后须重新查询。默认重复键错误在读取重复字段的值之前报告；`FirstWins` 忽略其值但仍校验完整语法。

从借用文本构造规范路径用 `PathBuf.fromNormalized(text)`，结果等同于 `PathBuf.from(text).normalize()`，省去中间的拥有型副本。两个入口均只做词法处理，不解析符号链接。

- `Child.tryRelease(mut self)` 和 `release(mut self)` 成功后关闭管道，重复释放成功；返回 `WouldBlock` 时保留子进程和全部管道，可继续 IO、等待并重试。旧代码若使用不可变绑定调用 `release`，需改用可变绑定。析构先关闭管道，不杀子进程：Windows 关闭进程句柄，POSIX 对尚在运行的子进程安排后台回收，后台线程无法创建时在当前线程等待。
- `env.vars()` 从一次批量枚举构造拥有型键值对，保持宿主顺序，在首个等号处分割。Windows 只取一次环境块；POSIX 不承诺与外部并发修改环境形成原子快照。
- `Vec.intoIter()` 以 O(1) 创建并按原序移出元素，提前退出仍析构剩余元素。JSON 数组解码复用这一所有权迭代器；对象解码按原始索引记录已消费字段，`finish()` 仍按输入顺序报告首个未知字段。

`core` 提供不依赖操作系统和堆的值、操作与接口。`runtime` 以纯 Zeno 实现宿主运行时并导出稳定 C ABI；`alloc` 提供拥有容器，`std` 提供宿主 IO、同步和调度并通过常规 `use runtime.*` 调用宿主能力。内建声明见 [lib/zeno](../../lib/zeno)。可见类型不自动带入实现代码或运行时。`std` 仅对 hosted 开放。

固定预导入包括基础类型、`Copy`、`Send`、`Sync`、`Escapable`、`Eq`、`Ord`、`Hash`、`Clone`、`Format`、`Iterator`、`ErrorFrom`、调用能力 `Fn`、`MutFn`、`OnceFn`、`Option`、`Some`、`None`、`Result`、`Ok`、`Err`、`Array`、`Table`、`Slice`、`MutSlice`、`Text`、`Bytes`、`MutBytes`、`panic`。提供 `alloc` 的目标另有 `String`、`Vec`、`Buffer`、`Box` 和 `Shared`。其他名字显式 `use`。预导入是编译器解析的固定身份，内建声明之间无需互相导入这些项。

| 数据 | 只读视图 | 可写视图 | 可增长拥有者 | 固定存储 |
| --- | --- | --- | --- | --- |
| 元素 | `Slice<T>` | `MutSlice<T>` | `Vec<T, A>` | `Array<T, N>` |
| 字节 | `Bytes` 即 `Slice<U8>` | `MutBytes` 即 `MutSlice<U8>` | `Buffer` 即 `Vec<U8>` | `Array<U8, N>` |
| UTF-8 | `Text` | 不提供 | `String` | 只读字符串字面量提供静态存储 |
| 单个值 | `-> T from ...`（借用返回） | `-> mut T from ...`（可写借用返回） | `Box<T>` / `Shared<T>` | 值本身 |
| 状态到值 | `table[.State]` | `table[.State] = v`（可写位置） | `Map<K, V>`（`find` + `at`/`atMut`） | `Table<K, V>` 用于封闭键集 |

- `len()` 和 `capacity()` 是方法，都标有 `@Pure @NoPanic @Total`，可以出现在契约和事实中。切片长度用元素计，文本长度用字节计，类型均为 `USize`。`view()` 与 `viewMut()` 借用已有存储，`MutSlice.splitAt(move self, mid)` 消费并拆分为两段互不重叠的可写切片。`Text.dropFirst(n)` 从字节偏移开始取后缀，`Text.slice(start, end)` 取字节区间，二者的 `requires` 要求不越界且落在字符边界。`startsWith(prefix)` 的 `ensures` 给出这两项事实。
- `Text`、`Slice` 和 `MutSlice` 不能用结构体字面量构造。空文本使用 `""`，空字节视图可用 `"".asBytes()`，可写切片由已有存储的 `viewMut()` 等接口取得。
- `Vec`、`Slice`、`MutSlice` 对 `T: Copy` 提供 `get(i) -> Option<T>`，对任意元素类型提供带 `requires i < self.len()` 的 `at(i) -> T from self`、`atMut(i) -> mut T from self` 及下标 `a[i]`（越界 panic，经事实系统证明时消除检查）。`Bytes.readU16Le(i)` 与 `readU16Be(i)` 的前置条件是 `i + 2 <= self.len()`，能证明时不做运行期检查，不要求自然对齐。`Array` 字面量从预期元素类型和元素数获得类型。
- 向量、切片和数组按元素比较。判等要求长度相同且对应元素相等；排序取第一个不同元素的顺序，共同前缀相等时较短的序列在前。比较使用元素的 `Eq` 或 `Ord`，不比较元素的内存表示。浮点 `cmp` 和排序将 NaN 放在数值之后，所有 NaN 排序等价；标量浮点运算符仍遵循 IEEE 的无序比较规则。
- `Array`、切片、`Vec` 与 `Text` 的整数下标在访问前校验范围；`Text` 下标读取单个字节，创建子文本则额外检查 UTF-8 字符边界。`Table` 使用对应枚举类型的键，判等和排序均按键的声明顺序比较各键对应的值。值类型满足 `Eq` 或 `Ord` 时，表也满足对应约束，并提供 `eq` / `ne` 或 `cmp` 方法。
- 元组及使用派生比较的记录、枚举载荷按字段声明顺序比较。遇到第一个不相等的字段便返回判等或排序结果，此后的字段比较不执行。
- 拥有容器默认唯一，扩容会失效所有指向该存储的视图与借用。`String<A>` 以 `Vec<U8, A>` 为存储，是纯 Zeno 泛型实现（UTF-8 校验、扩容、追加、截断、`intoBytes`、`FormatSink` 等均直接基于标准库代码）。`Map` 与 `Set` 在标准库中是纯 Zeno 泛型实现：稠密数组保存键/值，哈希表使用每 8 槽打包的 control word（7-bit 指纹、EMPTY/DELETED 标记与 SWAR 并行字节匹配）、7/8 负载上限、tombstone 与 32-bit dense 索引；所有键查找走零分配 `KeyView`。`pop`、`removeAt` 和 `replaceAt` 转交所有权。`Map.insert` 消费键和值并交回被替换的值。`Map<K, V>` 的查找接受任何实现 `KeyView<K>` 的类型，`Map<String, V>` 可以直接用 `Text` 查找，不需要为查找分配：对 `V: Copy` 提供便捷 `get(key) -> Option<V>`；对任意 `V` 提供两步接口 `find(key) -> Option<MapSlot>`（保证 `hasSlot(slot)`）配 `at(slot) -> V from self`、`atMut(slot) -> mut V from self`、`keyAt(slot) -> K from self`，一次哈希即可原地读写；槽位访问还会核对容器身份和结构代际，拒绝错误容器的槽位与已失效的槽位。当前槽位访问带有 `Panic` 效果。`Map` 不提供键下标 `map[key]`。`clone` 只在元素可复制或实现 `Clone` 时可用。
- 容器的分配器是类型参数，默认为 `GlobalAllocator`。`In` 形式的构造器按值接收分配器句柄并保存在容器中。默认分配关闭时须使用显式形式。容量乘法和增长检查溢出。`tryReserve` 失败保留原内容并返回 `AllocError`，普通分配失败按 [清单](MANIFEST.md) 处置。区域分配器的句柄是视图，见 [安全](SAFETY.md)。
- `core.alloc.GlobalAllocator.allocate(layout)` 可显式申请对齐的未初始化内存，也接受零字节布局。对齐为零或不是二的幂时返回 `InvalidLayout`；计入块头和对齐填充后的字节数溢出时返回 `TooLarge`；底层无法满足可表示的请求时返回 `OutOfMemory`。`Allocation.address()` 返回块地址；调用方可通过原分配器和原布局消费该句柄，全局分配也会随句柄析构释放。
- 自定义 `Allocator` 可以把分配请求转交给 `GlobalAllocator` 或 `PageAllocator`。这两个内建分配服务的效果为 `Alloc` 和 `State`；用户自己的 C 外部声明仍按外部调用检查，即使使用相同的链接符号。
- `ArenaAllocator.withCapacity` 创建固定容量区域。`ArenaRef.allocate` 按实际地址对齐请求；对齐填充计入容量，失败不消耗空间，单次释放不回收空间。零字节请求占用一个字节；区域析构时一次性释放全部空间，分配所得地址随之失效。
- `PageAllocator` 为每块分配保留独立的匿名虚拟内存映射，适用于大块或高对齐请求。`Allocation` 析构时释放映射；布局校验与 `GlobalAllocator` 相同。
- `Vec<T, A>` 直接使用传入的分配器。扩容失败时 `tryReserve` 保留原内容和容量；零大小元素不需要分配存储。`Vec.truncate` 和 `clear` 从末尾析构移除的元素，保留底层容量。`Vec.append` 转移来源向量中的元素，并通过来源分配器释放其存储。`Vec.clone` 和 `String.clone` 在原分配器中创建独立存储。
- `Vec.tryPush` 和 `Vec.tryAppend` 扩容失败时返回 `AllocError` 和原始元素或来源向量，目标向量的元素、长度和容量保持不变。
- `Vec.tryExtendFromSlice`、`String.tryPush` 和 `String.tryPushChar` 在扩容失败时返回 `AllocError`，不会追加任何内容。
- `String.tryFrom` 和 `String.tryFromIn` 将借用的 UTF-8 文本复制到拥有型字符串；分配失败时返回 `AllocError`，显式传入的分配器会被释放。
- `Bytes.tryReadU16Le`、`tryReadU32Le`、`tryReadU64Le` 及对应的 `Be` 方法在整个整数不在切片范围内时返回 `None`，包括偏移加宽度溢出的情况。`Vec<U8, A>.tryWriteU16Le`、`tryWriteU32Le` 和 `tryWriteU64Le` 一次追加完整整数，扩容失败时保留原字节、长度和容量。
- `String.tryFromUtf8` 和 `String.tryFromUtf8In` 校验和转移 UTF-8 字节，不复制、不分配；校验失败时连同错误交回原字节向量，保留分配器和容量。普通的 `fromUtf8` 和 `fromUtf8In` 在校验失败时消费字节向量。
- `String.truncate(n)` 最多保留 `n` 字节。若截断点落在 UTF-8 字符内部，则回退到该字符之前。
- `String.fromFormat` 和 `String.pushFormat` 正常返回时保证格式化完整；格式化器或输出端失败时 panic。需要恢复时使用 `String.tryFromFormat` 或 `String.tryPushFormat`，它们返回原错误。字符串输出端扩容失败报告 `FormatError.SinkFailed`。追加失败会先恢复原文本，已分配的容量可以保留。直接向一般 `FormatSink` 写入没有回滚保证。
- 基础类型的 `Format` 实现通过 `FormatSink` 写入文本，`Char` 写入字符本身。整数与浮点转换使用栈缓冲区。有限浮点数采用 C 数字区域设置和最近偶数舍入下的 `%.17g` 格式；次正规数通过整数运算处理，即使调用方开启次正规数清零也能保留其值。非有限值固定写成 `nan`、`inf` 或 `-inf`，不执行浮点运算；`parseF64` 只接受有限值。格式化保留调用方的数字区域设置、舍入模式和浮点异常标志；`parseF64` 不依赖调用方的舍入模式。
- `Map` 和 `Set` 的稠密索引可表示最多 2³² 个元素；`tryReserve` 超过上限时在分配前返回 `AllocError.TooLarge`，保持现有条目可用。
- `Map` 和 `Set` 的自定义分配器须实现 `Allocator + Copy`。键值存储和哈希索引都使用传入的句柄；用 `ArenaRef` 创建的表不能逃逸对应的 arena。哈希索引容量不变时，在原存储中清理删除标记；扩容失败时，已有条目仍可查询。
- `Map.insert` 替换已有键的值、`Set.insert` 遇到重复元素时，容器不分配存储，即使已经达到当前容量的负载上限。
- `Map.tryInsert` 和 `Set.tryInsert` 成功时返回普通插入的结果，内存不足或超过容量上限时返回 `AllocError` 和原始的键值对或元素。失败保留原有条目与有效的 `MapSlot`，已完成的预留可以保留。替换已有键或拒绝重复元素不分配存储。
- `Map` 和 `Set` 用 `Eq.eq` 判定同类型的键是否相等；相等的键必须有相同的哈希值。异类型查找使用查询键的 `KeyView.matches`。
- `Map.shrinkToFit` 和 `Set.shrinkToFit` 同时收紧稠密数组与哈希索引；空表会把所有存储归还给分配器，非空表可能需要先申请较小的替换块。已归还的空间能否立即复用取决于分配器。
- `OrderedMap` 的查找和插入平均 O(1)，更新已有键保留原插入位置；`remove`/`removeAt` 为保持顺序为 O(n)。`VecDeque` 两端 push/pop 为 O(1) 摊销，`at`/`atMut`/`replaceAt` 按逻辑下标访问。队列扩容按逻辑顺序迁移已初始化的连续区段（最多两段），不克隆或析构元素；容量换算为字节数溢出时在分配前 panic。`BitVec` 在下标越界写入时自动增长，`BitSet` 是不可分配的 64 位内联集合。
- `Map.tryShrinkToFit` 和 `Set.tryShrinkToFit` 在分配失败时返回 `AllocError`，已有条目仍可查询；部分存储可能已经收缩。
- `Box.newIn` 使用传入的分配器，`Box.tryNewIn` 将分配失败作为 `AllocError` 返回。析构先销毁内部值，再释放存储；`Box.intoInner` 只释放存储，把内部值交给调用方。
- `Shared.newIn` 和 `Shared.tryNewIn` 使用传入的分配器，把引用计数和内部值放在同一块存储中；只在最后一个持有者离开时析构内部值并归还存储。分配失败时，`tryNewIn` 返回 `AllocError` 并清理传入的值。
- 要在分配失败后继续使用原值或分配器，可调用 `Box.tryNewRecoverIn` 或 `Shared.tryNewRecoverIn`。它们连同 `AllocError` 交回两者的所有权；分配器内部状态仍取决于它自身的失败约定。
- `core.slice.validateUtf8(bytes)` 无分配地检查字节编码。`Text.fromUtf8` 校验后借用原字节切片；`String.fromUtf8` 使用同一校验并接管原缓冲区。`String::<A>.fromUtf8In` 也能接管使用自定义分配器的字节向量，并保留该分配器。两种拥有型转换都会消费无效输入。`std.fs.readToString` 和 `readDir` 遇到无法表示为 UTF-8 的输入时返回 `IoError.InvalidUtf8`。
- `core.char.parseF64` 按最近值舍入到 binary64，正好居中时取偶数，保留零的符号。它接受舍入后的有限结果（含次正规数），并拒绝会舍入为无穷的输入；解析不需要堆分配。
- `Box` 独占一个对象，`Shared` 显式克隆共享。原子计数的最后一次释放只销毁一次对象。共享不隐含可写。`Box<T>`、`Shared<T>` 与 `MutexGuard<T>` 支持字段和借用接收者的方法自动投影到内部 `.value`（`Box` 和 `MutexGuard` 按 `let`/`var` 决定只读或可写，`Shared` 始终只读），整体赋值与显式区分使用 `.value`。要调用载荷的消费方法，先用 `Box.intoInner(move box)` 取得拥有权。`Box.intoInner`、`Shared.strongCount` 与 `MutexGuard.unlock` 为关联函数以避免遮蔽内部方法，`Shared.clone()` 优先于投影。
- `Format` 把值写入 `FormatSink`。`String.fromFormat(value)` 把 `Format` 值收集为拥有的文本，`String.pushFormat(value)` 将它追加到现有字符串。`Format.format` 和 `Debug.debug` 都以泛型参数接收 `FormatSink`，效果按实际写入目标结算。基础类型可直接调用这两个接口；`Text` 和 `String` 的调试输出带引号并转义引号、反斜杠和 ASCII 控制字符。显式的 `Debug` 实现与 `@Derive(Debug)` 生成的结构体/枚举调试输出均可直接调用。含 `{value}` 或 `{value:debug}` 的模板可传给任意接受 `F: Format` 的函数，详见[字符串插值规范](SPEC.md#6-字符串插值)。
- `ErrorFrom<E>` 声明 `fun fromError(move error: E) -> Self`，供 `?` 转换错误类型。
- `Iterator` 声明关联类型 `type Item` 与 `fun next(mut self) -> Option<Self.Item>`，用于按值迭代（范围、视图切片、`Map.slots()` 与消费迭代）。内建容器同时支持 `for item in items`、`for mut item in mut items`、`for (k, v) in map`、`for (k, mut v) in mut map` 位置遍历。共享视图类型的迭代器按继承规则返回元素，不锁住迭代器本身。
- `Map.slots()` 返回拥有型槽位快照，不借用 Map 的存储。结构修改后，快照仍能产出旧句柄；用 `map.hasSlot(slot)` 验证后再调用 `at`、`atMut` 或 `keyAt`。需要借用整张 Map 遍历当前键值时，用位置遍历。
- 迭代器协议的 `next` 会推进迭代状态。对临时迭代器，循环持有临时值；对具名 `Copy` 迭代器，普通 `in iterator` 推进副本。具名非 `Copy` 迭代器可用 `in move iterator` 转移所有权，或用 `in mut iterator` 推进原值；显式可写借用持续到循环退出。
- `Map` 的位置遍历按未指定的顺序访问现有条目。`for (key, value) in map` 只读；`for (key, mut value) in mut map` 可原地替换值，键始终只读。遍历期间不能插入或删除条目。
- 向量的 `for move value in move vec` 与 `for value in (move vec).intoIter()` 均按原顺序转移元素。提前退出会析构剩余元素并归还向量存储。切片只借用元素，不能用消费式遍历移走元素。

### 形式契约覆盖

`core`、`alloc` 与 `std` 的常用公开接口在文档之外同时声明机器可读的 `requires` / `ensures` 契约子句，供 `check`、`verify`、`context` 与 `preview` 共用（`runtime` 导出接口改为以 `@May(...)` 与 `@NoAlloc`/`@NoPanic`/`@NoBlock` 声明效果边界）：

- `core.slice`：`Slice`/`MutSlice` 的 `get`、`view`、`startsWith`/`endsWith`、长度保持操作，以及 `Text` 的 `find`/`findByte`/`rfindByte`、`contains`、`trim*`、`isCharBoundary`、`fromUtf8`、`asBytes`、`slice` 的长度和结果约束。
- `alloc.string` / `alloc.vec` / `alloc.deque`：`push`/`pushChar`/`truncate`、`tryPush`/`tryReserve`、`writeU16Le`/`writeU32Le`/`writeU64Le`、`pop`/`clear`、`setByteLength` 等操作的旧长度、增长量、容量和边界保证。
- `alloc.map` / `alloc.set` / `alloc.orderedMap` / `alloc.bitSet`：`insert`/`remove`/`take`/`clear` 的长度变化、`hasSlot` 槽位保持、索引前置条件，以及 `BitSet`/`BitVec` 的位测试与增长边界。
- `core.hex` / `core.base64`：`encode`/`decode` 成功时写出长度满足 `encodedLength`/`decodedCapacity` 的关系。Base64 的 `decodedCapacity` 给出上界；解码带填充的合法输入只需容纳实际结果，目标过小时在写入前返回 `OutputTooSmall`。
- `std.buffered`：`BufReader.consume` 对缓冲长度的裁剪关系，以及 `ByteCursor` 的长度、位置、剩余量和 `setPosition`/`clear`/`writeAll` 状态约束。

后置条件按结果形态使用布尔蕴含（`result ==>`、`!result ==>`）、选项/结果模式蕴含（`result is Some(value) ==> ...`、`result is Ok(written) ==> ...`）或无前置分段（`true ==> ...`、`old(...) == 0`/`> 0`）；`requires` 同时用于正式调用检查、`context` 候选过滤与 `preview` 契约兼容性比较。契约只表达纯查询项、线性关系、布尔谓词、`hasSlot` 与常量折叠可处理的性质；路径内容、序列顺序、成员关系和并发时序仍由文档与行为测试承担。

## 标准库核心能力分层

内建库提供覆盖词法/语法分析、TOML/JSON 处理、确定性摘要、文件与进程操作以及线程并发的最小完备能力集合（声明见 [lib/zeno](../../lib/zeno)）：

| 层级 | 模块 | 核心能力 | 典型用途 |
| --- | --- | --- | --- |
| `core` | `mem` | `sizeOf`/`alignOf`/`offsetOf`、`swap`、`replace`、`Interior<T>` | 在不留空洞的前提下移出字段、底层布局计算 |
| `core` | `slice` / `char` | `Text` UTF-8 校验与检索（`fromUtf8`/`find`/`trim`/`lines`/`split`/`chars`/`byteAt`）、`Char` ASCII 分类与编码、`parseI64`/`parseU64`/`parseU64Radix`/`parseF64`、`Slice.splitAt`、`MutSlice.sort`/`sortBy`/`copyFromSlice`、`Bytes` 16/32/64 位整型读取 | 词法分析、字面量解析、确定性诊断排序、二进制缓存解码 |
| `core` | `hash` | `Sha256`、`Digest32`、具名非加密算法 `Fnv1a64`（流式 `update`/`updateText`/`finish` 与 `hash`/`hashText`）和 `Wyhash64`（标准 Wyhash 4.3 默认 secret） | 跨平台一致的 `Zeno.lock` / 源码指纹 / 哈希表与缓存键 |
| `core` | `net` | `Ipv4Addr`/`Ipv6Addr`/`IpAddr`/`SocketAddrV4`/`SocketAddrV6`/`SocketAddr`、`AddrParseError`、零分配解析与 RFC 5952 格式化 | 无堆、无宿主的 IP/端点地址计算、协议解析与序列化 |
| `core` | `hex` / `base64` | 零分配 `hex.encode`/`decode`/`encodedLength`/`decodedLength`/`nibble` 与 `base64.encode`/`decode`/`encodedLength`/`decodedCapacity`；`HexError`/`Base64Error` 报告输出过小、非法长度、非法字符与填充 | 二进制缓存、协议文本、测试向量与命令行编码 |
| `core` | `option` / `result` / `format` | `okOr`/`map`/`andThen`/`unwrapOr`/`ok`/`err`、`FormatSink`/`Format`/`Debug` | 错误传播、零中间分配输出 JSON 诊断与 LLVM IR |
| `core` | `json` | `JsonNumber`（规范 `Int`/`Uint`/`Float`、最短往返浮点输出）、`JsonError`/`JsonPosition`、增量零分配 `JsonByteLexer`（唯一词法与绝对位置状态机）、`JsonStructureParser`/`JsonEvent`、`JsonLexer` 封装、`JsonSink`/`JsonWriter` 流式写入器与字符串/数字输出原语 | 无堆环境下的 JSON 校验、增量词法/事件解析与流式输出 |
| `runtime` | `alloc` / `panic` / `io` / `net` / `fs` / `env` / `proc` / `sync` / `thread` / `task` / `time` / `random` / `signal` / `res` | 纯 Zeno 宿主运行时：页分配、系统分配器、内存映射（含只读文件 `mapFileReadOnly`）与权限控制、panic/OOM、控制台与文件 IO（按标志打开、seek、truncate、sync、多路 `poll`）、异步/同步套接字与每执行器多路 Reactor（kqueue / epoll / IOCP）、时间堆定时器与系统 DNS 解析、文件系统（扩展 `stat`、symlink/readLink/hardLink、chmod、setTimes、copyFile、renameNoReplace、临时文件/目录、syncDir）、环境写入/枚举与可执行文件路径、流式进程管道与等待/信号/回收、线程/TLS/读写锁/信号量/屏障、任务唤醒、高精度时钟、系统熵随机数、软信号，以及无锁 CAS 一次初始化的 `ZPKC` v1 原始资源索引与校验（`runtime.res.*`）；平台差异经 `sys/` 门面与 `sys/pal/{contract,posix,darwin,linux,windows}/` 契约后端按文件级 `@!Os` 与条件 `@Os use` 静态分派 | 编译产物与 `std` 的底层宿主能力；按接口 HIR 生成声明，统一由 `ZENO_RUNTIME_DIR` 定位，Debug 链接 `libzeno-runtime.a`，全平台 Release ThinLTO 严格链接 `libzeno-runtime.bc` 跨包内联 |
| `alloc` | `vec` / `string` / `map` / `set` / `box` / `shared` | `Vec`（`at`/`atMut`/`get`/`append`/`sort`/`sortBy`/`clear`/`truncate`）、`Buffer`（`writeU16Le`/`writeU32Le`/`writeU64Le`）、`String`（`withCapacity`/`pushChar`/`pushFormat`/`fromUtf8`/`intoBytes`）、`Map`（`find`/`at`/`atMut`/`keyAt`/`slots`/`swapValues`/`get`）、`Set`（`contains`/`insert`/`remove`/`take`）、`Box`/`Shared` | AST/HIR/MIR 符号表、IR 文本拼装、二进制缓存序列化 |
| `alloc` | `deque` / `orderedMap` / `bitSet` | `VecDeque<T, A = GlobalAllocator>`（环形双端队列，`pushBack`/`pushFront`/`popBack`/`popFront`/`at`/`atMut`/`replaceAt`/`clear`/`reserve`）、`OrderedMap<K, V, A = GlobalAllocator>`（保持插入顺序的哈希映射，零分配 `KeyView` 查找，`insert` 更新保留原位，`keyAt`/`valueAt`/`valueAtMut`/`remove`/`removeAt`）、定长 64 位 `BitSet` 与可增长 `BitVec<A>`（`set`/`clear`/`toggle`/`test`/`count`/`any`/`all`/`firstSet`/`lastSet`/`push`/`pop`/`resize`/`truncate`） | 确定性顺序映射、双端工作队列、位图集合与编译器/协议状态 |
| `alloc` | `json` | `JsonValue<A>`（含 `jsonBool`/`jsonI64`/`jsonString` 等构造器）、保序 `JsonObject<A>`/`JsonObjectView`（`Text` 零分配查找、延迟哈希索引）、基于 core 事件状态机的 `parseJson`/`parseJsonWith`/`parseJsonIn`/`parseJsonBytes`/`parseJsonPrefix`（`ParseOptions` 默认重复键 `Reject`，控制深度、重复键、数字越界与 BOM）、`toJsonString`/`toJsonStringWith`/`toJsonStringWithIn`、`encodeJsonString`/`encodeJsonStringIn`、面向内存 `String` 的 `JsonTextWriter<A>`（结构误用即 panic，支持借用/泛型分配器字符串数组）、`JsonEncode`/`JsonDecode`/`JsonDecoder`/`JsonArrayDecoder` 与带 `.field`/`[index]` 路径的 `JsonDecodeError` | 配置文件、协议与工具输出的通用 DOM 读写、类型化解码路径定位与保序内存 JSON 构建 |
| `std` | `io` | 同步 `print`/`println`/`eprint`/`eprintln`（忽略写入错误）、`writeStdout`/`writeStderr`（直接写入文本并报告写入错误）、`Reader`/`Writer`/`AsyncReader`/`AsyncWriter`、同步 `File`（`open`/`create`/`openWith`、`OpenOptions`、`seek`/`SeekWhence`、`truncate`、`sync`/`flush`、`close`）、`Stdin.readBlocking`（实现 `Reader`）、异步 `Stdin.read`（通过 `std.task.offload` 在当前执行器阻塞池执行宿主读并返回 buffer）、`IoError`（含 `UnexpectedEof`/`LineTooLong` 及网络连接/超时/地址占用/解析错误变体） | 诊断和协议输出、文件流读写、异步流接口组合与读取标准输入 |
| `std` | `net` | `TcpListener`/`TcpStream`/`TcpReadHalf`/`TcpWriteHalf`、`UdpSocket`（多播与收发）、`UnixListener`/`UnixStream`/`UnixReadHalf`/`UnixWriteHalf`（Windows 返回 `Unsupported`）、`Shutdown`、集中式套接字选项、`Resolver`（TTL 缓存）、`lookupHost`/`lookupHostBlocking`、`sleep`/`timeout` 与 Happy Eyeballs 连接；同步阻塞、非阻塞 `try*` 与零分配具名异步 `Future`（基于每执行器 Reactor） | TCP/UDP/Unix 服务端与客户端、异步高并发网络服务、系统 DNS 解析与超时期控制 |
| `std` | `buffered` | 纯 Zeno `BufReader`（`fillBuf` 零拷贝、`consume`、`readExact`、带 `maxBytes` 上限的 UTF-8 `readLine`、`intoInner`）、`BufWriter`（批量写、`writeAll`、`flush`、`intoInner`）、`ByteCursor`（实现 `Reader`/`Writer`/`FormatSink` 的内存读写游标）、`copy` | 批量读写降低系统调用、网络协议解析与序列化的零 IO 单测 |
| `std` | `fs` / `path` | `readToString`/`readBytes`/`writeText`/`writeBytes`/`writeAtomic`、`createDir`（原子独占，已存在返回 `AlreadyExists`）/`createDirAll`/`rename`/`removeFile`/`exists`/`tryExists`/`metadata`/`canonicalize`/`readDir`（稳定字典序）、`walkDir`/`WalkDir`/`WalkEntry`（确定性深度优先遍历，不跟随符号链接）、`stat`/`Stat`（跟随符号链接的扩展元数据）、`symlink`/`readLink`/`hardLink`/`chmod`/`setTimes`/`copyFile`/`renameNoReplace`/`tempFile`/`tempDirectory`/`syncDir`、`PathBuf` | 源码与清单加载、模块路径规范化、递归文件扫描、`Zeno.lock`/`Zeno.api`/缓存原子发布 |
| `std` | `temp` | `TempDir.create`/`createIn`/`path`/`close`（析构自动递归清理）；宿主临时根由运行时按平台解析（Unix 为 `TMPDIR` 或 `/tmp`，Windows 使用系统临时目录）；`prefix` 必须是空或单个路径组件；名称包含进程 ID、时间与进程内序号，并通过 `fs.createDir` 独占创建重试避免竞态 | 并发工具链、测试和临时工作目录 |
| `std` | `env` / `process` | `env.args`/`tryArgs`/`var`/`tryVar`/`currentDir`/`setVar`/`unsetVar`/`vars`/`EnvVar`/`setCurrentDir`/`executablePath`；`tryArgs` 报告参数编码、读取或分配错误；`tryVar` 区分未设置、空值和查询错误；`process.processId`/`exit`、`Command`（`arg`/`args`/`env`/`currentDir`/`status`/`output`/`spawn`）、流式 `Child`（`writeStdin`/`writeStdinAll`/`closeStdin`/`readStdout`/`readStderr`/`wait`/`tryWait`/`waitTimeout`/`kill`/`release`）；`ProcessError` 区分无效输入、路径编码错误、宿主分配失败与未完成状态 | CLI 参数解析、环境变量配置、调用 `clang`/链接器与执行示例测试 |
| `std` | `time` | `Duration`、`Instant`、`SystemTime`；`sleep`、`wallUnixNanos`、`localOffsetSecs`；`tryNow` 和 `Instant.tryElapsed` 区分读取错误和有效零值，`now`、`elapsed` 保留零值回退 | `--timings` 阶段计时、共享缓存 14 天过期淘汰 |
| `std` | `thread` / `sync` / `task` | `Mutex`/`MutexGuard`（纯 Zeno 持有宿主句柄与载荷指针，经运行时同步 ABI 加锁/释放）、`RwLock`/`ReadGuard`/`WriteGuard`、`Semaphore`、`Barrier`、`Condvar`（`waitTimeout` 接收纳秒）、`Once`（不捕获变量的 C 回调）、`Atomic<U64>`/`AtomicBool`/`AtomicU32`/`AtomicUsize`（顺序一致、无锁内联原子）；`Thread.spawn`/`join`（纯 Zeno 管理作业上下文与结果生命周期，经运行时线程 ABI 启动/汇合）、`currentId`/`yieldNow`/`TlsKey`；`Executor`/`Scope`/`Task`/`spawn`/`offload`（双 worker 池、单次分配 `TaskCell`、无锁 worker 队列/工作窃取、idle 唤醒与首 poll 内联、节点级等待与安全 WakeSlot Waker、非泛型共享状态的无锁 Scope 完成队列、任务内当前调度器解析） | 同步、共享状态保护与异步任务调度 |
| `std` | `concurrentMap` | [`ConcurrentMap<K,V>` 的单键操作、所有权和分片策略](CONCURRENCY.md#21-并发-map) | 多线程读写共享键值表 |
| `std` | `random` / `signal` | `random.fill`/`u64`（宿主熵源）；`signal.setDefault`/`ignore`/`raise` | 随机数、令牌与进程信号处置 |
| `std` | `os` | `Handle.fromFile`、`closeChecked`、`closeBestEffort` | 转移文件句柄所有权；两种关闭方式都消费句柄 |
| `std` | `json` | `JsonEventReader<R: Reader>`（基于 core 增量词法/结构状态机的 token 事件流、`skipValue`、绝对行列位置）、`JsonReader<R: Reader>`（同一事件流上构建 DOM，支持 JSON Lines）、`readJson`/`readJsonWith`、泛型 `JsonEncode` 的 `writeJson`/`writeJsonWith`、`JsonIoError` | 大文件、管道与协议流的增量事件读取、流式 DOM 解码与编码输出 |
| `std` | `res` | 零拷贝只读静态资源访问：`ResData`（16B 借用 `.rodata`/`mmap` 内存，提供 `view`/`len`/`isEmpty`/`asText`/`toBuffer`/`toString`），以及 `open`/`openIn`/`appOpen`/`get`/`getText`/`getIn`/`getTextIn`/`app`/`appText`/`exists`/`appExists`/`list`/`appList`/`verifyAll` | 跨 `embed` 与 `external` 载体透明读取根应用及依赖模块 `res/` 静态资产 |
| `std` | `test` | 可选测试断言 `fail`/`assertTrue`/`assertFalse`/`assertEq`/`assertNe`/`assertApproxEq`；比较在快路径零分配，仅失败时通过 `Debug` 格式化值并 panic；另提供生成测试入口使用的内部环境区间选择辅助 | 包级 `tests/**` 黑盒测试与 hosted 单文件 `example` 的富断言 |

`process.exit(code)` 不返回，不执行 Zeno 析构，也不会触发 Zeno 的 panic 或 OOM 处理；可从自定义 panic 或 OOM 处理器调用。

直接向标准输出或标准错误写入文本或字节、从标准输入同步读取、对已打开的文件执行单次读写或刷盘，以及读取时钟，都可以在 `@NoAlloc @NoPanic` 函数中调用。I/O 仍可能阻塞，并通过 `IoError` 报告宿主错误。

`PathBuf` 按宿主规则进行纯词法处理，不解析符号链接。Unix 只把斜杠作为分隔符；Windows 的普通路径也接受反斜杠，并区分盘符相对路径、盘符根和 UNC 共享根。Windows 下，以单个斜杠或反斜杠开头且没有盘符或共享名的路径仍相对于当前驱动器；拼接时保留原有盘符或共享名。规范化不会越过根，也不会改写逐字路径；需要查询文件系统时调用 `fs.canonicalize`。

`Vec.tryShrinkToFit` 将非零大小元素的容量缩到当前长度。需要分配替换存储而分配失败时，原有元素和容量不变。空向量会把存储交还分配器。

`File.write` 和 `BufWriter` 的 `Writer.write` 都可能短写，调用方可按返回的字节数继续提交剩余部分。`BufWriter.flush` 写入失败时仅保留尚未写出的字节。`File.writeAll` 和 `BufWriter.writeAll` 会循环写完，但出错时可能已有部分输入写出，不应直接重试整段。

`Reader.read`、`Writer.write` 和 `Writer.flush` 允许分配，例如暂存解码数据或扩展内存流。仅依赖 `Reader` 或 `Writer` 接口约束的泛型代码不能把这些操作声明为 `@NoAlloc`。

自定义流应把本次读取或接收的字节数作为成功返回，即使只处理了部分输入。返回错误表示本次没有传输字节；这样缓冲适配器才能安全重试 `Interrupted` 或在 `WouldBlock` 后继续。对非空目标，读取返回零表示 EOF；写入非空输入时，成功返回值必须大于零。缓冲 writer 报错前仍可能写出之前已接收的数据。

`BufReader.tryWithCapacity` 和 `BufWriter.tryWithCapacity` 分配失败时返回 I/O 错误和原始流，调用方可以继续使用原始流或以较小容量重试。容量为零时按一字节处理。

`BufWriter.drain()` 只把当前缓冲写给底层 writer，可继续使用同一个适配器；出错时仅保留未写出的后缀。`BufWriter.flush()` 还调用底层 `flush`：文件的 `flush` 等价于 `sync`，要求持久化。`tryIntoInner` 排空成功后交出底层 writer，不调用其 `flush`；排空失败则返回错误和原适配器。

`JsonReader.intoInner()` 和 `JsonEventReader.intoInner()` 交回包含尚未解析后缀的缓冲 reader；读取一个完整值后，可继续读取同批预读的分隔空白和下一条记录。

`runtime.io.pollWithScratch` 与 `poll` 返回相同就绪信息；前者接收与输入输出不重叠、至少每项一个 `U64` 的临时存储，可跨调用复用，不分配堆内存。原 `poll` 在 POSIX 超过 32 项时可分配临时存储。Windows 的同步管道仍通过定时探测等待；提供 scratch 时每次等待只在首轮查询句柄类型。

`walkDir` 按当前目录保存已排序的名称和类型，产出条目时再构造路径。POSIX 直接使用目录记录中已知的类型，未知类型才调用 `lstat`；目录枚举不是原子快照，已被并发删除的条目仍可能出现在结果中。

`BufReader.readLine` 返回 `IoError.LineTooLong` 时保留完整的已读前缀，调用方可以增大上限重试。输出可以是使用自定义分配器的 `String<A>`；输出无法扩容时，字符串保持不变，完整的行留在读缓冲区，可换一个输出重试。跨缓冲区的长行可能扩大内部存储；格式无效的 UTF-8 行仍会被消费。

`BufReader.readExactWithProgress` 失败时返回 I/O 错误与已写入目标缓冲区的字节数。已读前缀已从流中消费，调用方可从输出缓冲区中尚未填充的位置继续。

`BufReader.copyTo` 将数据复制给 `Writer`，只消费目标已接受的字节，且不调用目标的 `flush`。失败时返回本次复制的进度；重试使用同一个缓冲读取器即可接续。普通 `copy` 的临时缓冲区无法在失败后取回。

`copyWithScratch` 使用调用方提供的非空字节缓冲区，复制操作本身不为缓冲区分配内存，也不刷新目标。底层流仍可分配；如果需要在写失败后续传未写出的字节，请使用 `BufReader.copyTo`。

`BufReader.tryIntoInner` 仅在没有尚未消费的缓冲数据时交出底层 reader；否则原样返回适配器，调用方可先消费预读数据。

`File.writeAllWithProgress` 和 `BufWriter.writeAllWithProgress` 失败时返回 I/O 错误与本次输入已接受的字节数，可从剩余后缀续写。若 `BufWriter` 排空先前缓冲的数据时失败，本次输入的进度为零。

`Condvar.waitTimeout` 将非整毫秒的时长向上取整后交给宿主等待，避免把正的亚毫秒时长变成立即超时。零时长仍会释放并重新获取互斥锁。唤醒可能是虚假的，调用方仍应重新检查谓词。

创建 `Condvar` 和 `Once` 时，资源不足通过返回值报告。`Condvar` 的等待和通知操作不分配，操作失败通过返回值报告；等待仍可能阻塞。`Once.call` 的效果还取决于传入的回调。

`writeStdoutBytes` 和 `writeStderrBytes` 写入原始字节，失败时报告已写入的字节数。即使中断位置在 UTF-8 字符内部，也能传入剩余字节续写。

在 macOS 和 Linux 上，如果继承的非阻塞标准流暂时无法读写，会返回 `IoError.WouldBlock`。等待流就绪后再重试；输出流应从尚未写入的后缀继续。

macOS 上，Zeno 的 `Command` 会协调并发启动，避免其他 `Command` 在内部管道尚未设置关闭继承标记时创建子进程。宿主应用若通过 C 接口自行并发创建子进程，需自行限制描述符继承。

Windows 上，`Command.output()` 只向子进程传递捕获所需的 stdout、stderr 和可用的 stdin 句柄。它不会改变父进程 stdin 的继承标志，也不会把其他捕获命令的管道传给该子进程。宿主应用若自行并发创建子进程，也应限制句柄继承。

`AtomicBool`、`AtomicU32` 与 `AtomicUsize` 是和 `Atomic<U64>` 同级的内建原子类型，分别占 1/4/8 字节并直接在内存上执行顺序一致原子操作；`AtomicBool` 使用单字节存储并对外保持 `Bool` 接口。所有原子类型都可用 `Shared` 跨线程共享，支持 `load`、`store`、`exchange`、`compareExchange`，整数类型另支持 `fetchAdd`/`fetchSub`，布尔类型支持 `fetchXor`。

`TempDir` 采用 RAII：正常离开作用域时尽力递归删除目录，`close` 显式返回清理错误；`createIn` 允许指定已存在的父目录，`create` 使用宿主临时根。临时目录通过独占 `createDir` 创建，名称冲突时重试，不会复用或删除其他进程创建的目录。`walkDir` 返回按 `readDir` 字典序深度优先遍历的迭代器，每个 `WalkEntry` 带相对深度，符号链接作为条目返回但不继续进入。

`std.task.isCancellationRequested()` 查询当前运行时任务的取消标记，普通线程中返回 `false`。查询通过线程局部当前任务指针 O(1) 读取任务原子状态，不分配内存也不加锁。`Executor.withWorkerCount`/`withWorkerCounts`/`run` 是唯一的同步入口与执行器构造方式；`std.task.spawn`/`offload` 在当前任务所属调度器上创建 `Task<T>`；`Task<T>` 实现 `Future<Result<T, TaskError>>` 并提供 `cancel`，析构时未完成任务会取消并收尾；`Scope<T>` 提供 `spawn`/`joinAll`/`next`/`cancelRemaining` 与作用域清理。所有 `async fun` 统一使用协程状态机并在首次 `poll` 执行函数体，`Stdin.read` 通过 `std.task.offload` 在当前执行器阻塞池异步执行宿主读。整体设计见 [并发与异步](CONCURRENCY.md)。诊断见 [CLI 契约](CLI_CONTRACT.md)。

`core.char.parseU64Radix` 接受运行时选定的进制，无需调用者先证明范围。空输入返回 `ParseIntError.Empty`；非空输入使用 2 至 36 以外的进制时返回 `ParseIntError.InvalidDigit`。

## 主题 API

[theme.zn](../../examples/theme.zn) 完整定义了按钮的四种状态、浅色主题和品牌主题。在应用中将该文件放在 `src/ui/theme.zn`，调用者只依赖主题、状态和查询函数。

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

## 系统观测、文件锁、文件监听、进程组与共享内存

本节列出通用系统级宿主抽象（[编译架构优化方案 D0](COMPILER_ARCHITECTURE_PLAN.md#82-标准化能力下沉边界d0) 已落地），按四层标准库边界由 `lib/zeno/runtime` PAL/ABI 与 `lib/zeno/std` 统一交付，避免编译器或常驻服务维护私有 OS FFI。

| 归属模块 | 公开接口 | 行为契约与平台实现约束 |
| --- | --- | --- |
| `std.io`（`OwnedFile` 方法）+ `runtime.io` | `lockExclusive` / `tryLockExclusive` / `lockShared` / `tryLockShared` / `unlock` | 跨进程文件锁：`tryLock*` 遇争用返回 `Ok(false)` 而非阻塞；进程退出或文件句柄关闭时由 OS 内核自动释放。POSIX 基于 `flock`，Windows 基于 `LockFileEx`/`UnlockFileEx` |
| `std.fs` + `runtime.fs` | `WatchId`、`WatchEventKind`、`WatchEvent { watchId, path, kind }`、`FileWatcher`（`new`、`watch(path, recursive)`、`unwatch`、`tryNextEvent`、`nextEventBlocking`、`nextEventTimeout`、`nextEvent` 异步 Future、`close`） | 平台原生事件监听，不轮询全树 `stat`：macOS 经 `libSystem` 的 `dlopen`/`dlsym` 懒解析 `CoreServices` `FSEvents` + GCD `dispatch_queue`（零 `-framework CoreServices` 链接依赖；回调运行在外部 GCD 线程，严禁访问 Zeno TLS，仅做最小锁入队与跨线程安全唤醒）；Linux 基于 `inotify` + `eventfd`；Windows 基于 `ReadDirectoryChangesW` + IOCP。内核事件队列溢出时产出 `RescanRequired` 通知调用方做增量复核 |
| `std.process` + `runtime.proc` | `tryIsAlive` / `isAlive` / `sendSignal` / `terminate` / `killPid`、`Command.newProcessGroup`、`Child.{id, terminate, signalGroup, terminateGroup, killGroup}` | `isAlive`/`tryIsAlive` 在 POSIX 使用 `kill(pid, 0)`（区分 `EPERM` 存活与 `ESRCH` 不存在），Windows 使用 `OpenProcess` + `GetExitCodeProcess`；`newProcessGroup` 在 POSIX 子进程内调用 `setpgid(0, 0)` 并由 `signalGroup`/`terminateGroup`/`killGroup` 向进程组发信号（`kill(-pgid, sig)`），Windows 绑定 Job Object（`JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`）确保取消或父进程异常退出时整棵子进程树无残留 |
| `std.signal` + `runtime.signal` | `SignalKind`（`Interrupt`/`Terminate`）、`ShutdownSignal`（`subscribe`、`tryTriggered`、`isTriggered`、`reset`、`waitBlocking`、`waitTimeout`、`wait` -> `ShutdownFuture`、`unsubscribe`、RAII `destroy`） | 异步信号处理器严格只写自管道单字节（async-signal-safe，不触碰 Zeno 堆分配或锁），由监听线程桥接阻塞等待与跨线程安全异步 `Waker` 唤醒；Windows 通过 `SetConsoleCtrlHandler` 唤醒 |
| `std.os` + `runtime.os` / `runtime.alloc` | `availableParallelism() -> USize`、`pageSize() -> USize`、`MemoryStats { rssBytes, peakRssBytes, virtualBytes }`、`processMemoryInfo() -> Result<MemoryStats, IoError>`、`drainThreadAllocatorCache()`、`releaseUnusedMemory() -> Bool` | `availableParallelism` 查询当前进程可用逻辑 CPU 数（下限 `1`）；`pageSize` 返回 OS 页大小；`processMemoryInfo` 读取真实 RSS、峰值 RSS 与虚拟内存（macOS `task_info(MACH_TASK_BASIC_INFO)` + `getrusage`、Linux `/proc/self/statm` + `/proc/self/status`、Windows 动态解析 `K32GetProcessMemoryInfo`）；`releaseUnusedMemory` 排空 `runtime.alloc` 线程本地小块缓存并尽力通知宿主分配器归还空闲页（macOS `malloc_zone_pressure_relief`、Linux 弱解析 `malloc_trim(0)` 兼容 glibc/musl、Windows `HeapCompact`） |
| `std.os` + `runtime.os` | `SharedMemory`：`create`、`createOrOpen`、`createUnique`（≤30B 短名）、`createAnonymous`、`open`、`openReadOnly`、`unlinkName`、`len`、`isEmpty`、`name`、`isReadOnly`、`asBytes`、`asMutBytes`、`tryAsMutBytes`、`unlink`、`keepOnDrop`、`close`（RAII `destroy`） | 跨进程页映射共享内存，RAII 析构自动解除映射；视图借用严格受 `self` 生命周期约束。POSIX 基于 `shm_open` + `mmap`（匿名段使用 `MAP_ANON`；macOS 受 `PSHMNAMLEN = 31` 字节上限约束，`createUnique` 生成 ≤30B 短名，并可在对端确认映射后通过 `unlink()` 提前摘除名字防止 `/dev/shm` 残留）；Windows 基于 `CreateFileMappingW` + `MapViewOfFile` 由内核引用计数自动回收。`asBytes`/`asMutBytes` 的内存健全性要求借用期间无外部进程并发写（跨进程槽位互斥由调用方显式同步协议或槽位租约封装保证，与 ZMM 别名规则一致） |

配套协作并发原语（`std.sync.Channel<T>`、`std.sync.AsyncSemaphore`、`std.task.CancellationToken.child()` 与 `withCancellation`/`select2`）见[并发与异步协作原语](CONCURRENCY.md#9-通用协作原语通道异步加权信号量与级联取消)。
