# `lib/zeno/alloc/` AI 指南（拥有型堆容器库 `alloc`）

`alloc`（`Zeno.toml`：`profile = "freestanding"`, `allocator.default = false`, `panic.strategy = "trap"`, 全 `[trust] = false`）定义拥有型容器。`Vec`、`Box` 和 `Shared` 直接使用各自的分配器；`String<A>` 以 `Vec<U8, A>` 保存 UTF-8 字节；`Map`/`Set` 使用稠密存储和打包 control word，内部向量使用调用方提供的可复制分配器。

## 模块职责

| 文件 | 类型与职责 | 对应编译器 shim / 运行时模块 |
| --- | --- | --- |
| `src/vec.zn` | `Vec<T, A = GlobalAllocator>`、`Buffer = Vec<U8>`；标准库负责存储、增长、元素转移和析构 | 编译器使用结构体开头的指针和长度实现下标与迭代。 |
| `src/string.zn` | 拥有型 UTF-8 `String<A = GlobalAllocator>`，以 `Vec<U8, A>` 保存字节。`pushFormat` 通过 `FormatSink` 写入，`truncate` 保留完整字符。 | 无字符串运行时；基础类型的格式化实现见 `core.format`。 |
| `src/deque.zn` | 纯 Zeno 环形双端队列 `VecDeque<T, A = GlobalAllocator>`，两端 O(1) 摊销入队/出队，`at`/`atMut`/`replaceAt` 按逻辑下标访问，支持显式分配器 `emptyIn`/`withCapacityIn` | 无编译器 shim |
| `src/orderedMap.zn` | 纯 Zeno 插入顺序 `OrderedMap<K, V, A>`：稠密 keys/values 数组保持插入顺序，开放寻址槽表支持零分配 `KeyView` 查找；更新保留位置，删除为保序 O(n) | 无编译器 shim；`keyAt`/`valueAt` 按稠密索引访问 |
| `src/bitSet.zn` | 纯 Zeno 64 位内联 `BitSet`（`copy`）与可增长 `BitVec<A = GlobalAllocator>`（`Vec<U64, A>` 存储），提供位测试、设置、清除、翻转、计数、首末位与增删/截断 | 无编译器 shim |
| `src/map.zn` | **纯 Zeno** SwissTable 风格 `Map<K, V, A = GlobalAllocator>`：稠密 keys/values 数组、每 8 槽打包 `control: Vec<U64>`（7-bit 指纹 + EMPTY/DELETED + SWAR 并行匹配）、32-bit dense 索引、7/8 负载上限、tombstone、generation 校验的 `MapSlot`（`find` → `at`/`atMut`/`keyAt`，不提供 `map[key]`），零分配 `KeyView<K>` 查找 | 无编译器 shim（纯 Zeno 泛型方法体） |
| `src/set.zn` | **纯 Zeno** 仅键稠密存储 `Set<T, A = GlobalAllocator>`，复用与 Map 相同的 control word/指纹/7/8 负载/tombstone/generation 设计与零分配 `KeyView<T>` 查询 | 无编译器 shim（纯 Zeno 泛型方法体） |
| `src/box.zn` | 独占堆对象 `Box<T, A = GlobalAllocator>`；`Box.intoInner` 转移值并归还存储 | 编译器通过首字段指针实现 `.value` 投影 |
| `src/shared.zn` | 引用计数共享堆对象 `Shared<T, A = GlobalAllocator>`；最后一个持有者先析构值，再把存储归还原分配器 | 编译器通过块头中的 payload 指针实现只读 `.value` 投影；`Shared.clone()` 优先于内层方法 |
| `src/json.zn` | **纯 Zeno** `JsonValue<A>`（`Null`/`Bool`/`Number`/`String`/`Array`/`Object` 与 `jsonBool`/`jsonI64`/`jsonString` 等构造器）、保序 `JsonObject<A>`（小对象线性扫描、大对象延迟建哈希索引，支持 `Text` 零分配查找与 `JsonObjectView`）、基于 `core.json` 事件状态机的严格 RFC 8259 DOM 解析器（`ParseOptions` 默认重复键 `Reject`，控制数字越界、深度、BOM）、`JsonEncode`/`JsonDecode`/`JsonDecoder` 与带 `.field`/`[index]` 路径的 `JsonDecodeError`、`JsonArrayDecoder<A>`、面向内存 `String` 的高层构建器 `JsonTextWriter<A>`（包装 `core.json.JsonWriter<String<A>>`，结构非法立即 panic）与 `Format`/`Debug`/`Clone`/`Eq` | 无编译器 shim（纯 Zeno）；`Format` 输出紧凑 JSON，`Eq` 对对象忽略成员顺序 |

## 修改注意点

1. **分配器参数约定**：带 `In` 后缀的构造器按值接收显式分配器实例；`Map`/`Set` 需要 `A: Allocator + Copy`，使内部向量可各自持有同一个分配器的句柄；`tryReserve` 返回 `Result<..., AllocError>` 且失败时保持原内容不变。
2. **视图失效与 `MapSlot` 契约**：扩容操作会使指向容器存储的视图与借用失效。编译器在 `sema/effectBounds.zn` 中按局部绑定身份追踪 `MapSlot`：成功解包 `Map.find` 或通过 `map.hasSlot(slot)` 检查后，可调用 `at`、`atMut`、`keyAt`；改变映射或槽位的操作会使相关证明失效。`MapSlot` 的索引、所属映射和代数均为私有字段；移动映射保留运行时身份，若要用旧槽位访问新绑定，可先调用 `hasSlot` 验证。
3. **向量存储**：`Vec` 按值保存分配器和存储令牌，尾部元素按逆序析构后将令牌交还原分配器。批量复制使用 `core.raw`，保持容量和长度在分配失败时不变。向量头的前两个字段与编译器下标、迭代的降级约定相同。
4. **快速测试**：`out/bootstrap/zeno test lib/zeno/alloc`（覆盖同级 `tests/` 下的 `vec.zn`、`string.zn`、`map.zn`、`set.zn`、`containers.zn`）或 `python3 scripts/run_spec_tests.py --compiler out/bootstrap/zeno --category package-tests --filter alloc`。
