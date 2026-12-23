# `lib/zeno/alloc/` AI 指南（拥有型堆容器库 `alloc`）

`alloc`（`Zeno.toml`：`profile = "freestanding"`, `allocator.default = false`, `panic.strategy = "trap"`, 全 `[trust] = false`）定义拥有型容器。`Vec`、`Box` 和 `Shared` 直接使用各自的分配器；`String<A>` 以 `Vec<U8, A>` 保存 UTF-8 字节；`Map`/`Set` 使用稠密存储和打包 control word，内部向量使用调用方提供的可复制分配器。

## 模块职责

| 文件 | 类型与职责 | 对应编译器 shim / 运行时模块 |
| --- | --- | --- |
| `src/vec.zn` | `Vec<T, A = GlobalAllocator>`、`Buffer = Vec<U8>`；标准库负责存储、增长、元素转移和析构 | 编译器使用结构体开头的指针和长度实现下标与迭代。旧 `runtime.vec.*` ABI 独立于标准库向量。 |
| `src/string.zn` | 拥有型 UTF-8 `String<A = GlobalAllocator>`，以 `Vec<U8, A>` 保存字节。`pushFormat` 通过 `FormatSink` 写入，`truncate` 保留完整字符。 | 无字符串运行时；基础类型的格式化实现见 `core.format`。 |
| `src/map.zn` | **纯 Zeno** SwissTable 风格 `Map<K, V, A = GlobalAllocator>`：稠密 keys/values 数组、每 8 槽打包 `control: Vec<U64>`（7-bit 指纹 + EMPTY/DELETED + SWAR 并行匹配）、32-bit dense 索引、7/8 负载上限、tombstone、generation 校验的 `MapSlot`（`find` → `at`/`atMut`/`keyAt`，不提供 `map[key]`），零分配 `KeyView<K>` 查找 | 无编译器 shim（纯 Zeno 泛型方法体） |
| `src/set.zn` | **纯 Zeno** 仅键稠密存储 `Set<T, A = GlobalAllocator>`，复用与 Map 相同的 control word/指纹/7/8 负载/tombstone/generation 设计与零分配 `KeyView<T>` 查询 | 无编译器 shim（纯 Zeno 泛型方法体） |
| `src/box.zn` | 独占堆对象 `Box<T, A = GlobalAllocator>`；`Box.intoInner` 转移值并归还存储 | 编译器通过首字段指针实现 `.value` 投影 |
| `src/shared.zn` | 引用计数共享堆对象 `Shared<T, A = GlobalAllocator>`；最后一个持有者先析构值，再把存储归还原分配器 | 编译器通过块头中的 payload 指针实现只读 `.value` 投影；`Shared.clone()` 优先于内层方法 |

## 修改注意点

1. **分配器参数约定**：带 `In` 后缀的构造器按值接收显式分配器实例；`Map`/`Set` 需要 `A: Allocator + Copy`，使内部向量可各自持有同一个分配器的句柄；`tryReserve` 返回 `Result<..., AllocError>` 且失败时保持原内容不变。
2. **视图失效与 `MapSlot` 契约**：扩容操作会使指向容器存储的视图与借用失效；`Map.find` 的 `@Ensures(result is Some(slot) ==> self.hasSlot(slot))` 与 `at`/`atMut` 的 `@Requires(self.hasSlot(slot))` 配合 `sema/effectBounds.zn` 的槽位事实系统（按注解形参名映射到调用实参名）。`MapSlot` 的索引、所属映射和代数均为私有字段；移动映射保留其身份，另一个映射的槽位始终无效。
3. **向量存储**：`Vec` 按值保存分配器和存储令牌，尾部元素按逆序析构后将令牌交还原分配器。批量复制使用 `core.raw`，保持容量和长度在分配失败时不变。向量头的前两个字段与编译器下标、迭代的降级约定相同。
4. **快速测试**：`out/bootstrap/zeno test lib/zeno/alloc`（覆盖同级 `tests/` 下的 `vec.zn`、`string.zn`、`map.zn`、`set.zn`）或 `python3 scripts/run_spec_tests.py --compiler out/bootstrap/zeno --category package-tests --filter alloc`。
