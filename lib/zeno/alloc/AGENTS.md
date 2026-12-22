# `lib/zeno/alloc/` AI 指南（拥有型堆容器库 `alloc`）

`alloc`（`Zeno.toml`：`profile = "freestanding"`, `allocator.default = false`, `panic.strategy = "trap"`, 全 `[trust] = false`）定义具备明确分配与释放边界的拥有型容器。`string.zn`、`map.zn` 与 `set.zn` 已沉淀为纯 Zeno 泛型实现：`String<A>` 以字段 `bytes: Vec<U8, A>` 为存储（UTF-8 校验、扩容、push/truncate/intoBytes/FormatSink 等均为纯 Zeno），`Map`/`Set` 使用稠密存储 + 打包 control word 的 SwissTable 风格哈希表；`vec`/`box`/`shared` 的主体仍为内建声明，由 `compiler/src/llvm/shimsCollections.zn`（及 `shimsHost.zn`）降级到 `runtime/src/{vec,box,alloc}.zn`。

## 模块清单（6 个 `.zn` 文件）

| 文件 | 类型与职责 | 对应编译器 shim / 运行时模块 |
| --- | --- | --- |
| `src/vec.zn` | `Vec<T, A = GlobalAllocator>`、`Buffer = Vec<U8>`（`at`/`atMut`/`get`/`push`/`pop`/`replaceAt`/`sort`/`sortBy` 等） | `llvm/shimsCollections.zn::buildVectorShim` → `runtime/src/vec.zn` |
| `src/string.zn` | **纯 Zeno** 拥有型 UTF-8 `String<A = GlobalAllocator>`：字段 `bytes: Vec<U8, A>`，完整实现 `empty`/`withCapacity`/`from`/`fromUtf8`/`fromFormat`/`view`/`asBytes`/`intoBytes`/`reserve`/`tryReserve`/`push`/`pushChar`/`clear`/`truncate` 及 `Format`/`FormatSink`/`Clone`/`Eq`/`Ord`/`Hash`/`KeyView`；`pushFormat` 的基础类型格式化仍由编译器最小 shim 桥接 | 无运行时模块（`runtime.string.*` 已移除）；`llvm/shimsCollections.zn::buildStringShim` 仅保留 `pushFormat` 格式化桥 |
| `src/map.zn` | **纯 Zeno** SwissTable 风格 `Map<K, V, A = GlobalAllocator>`：稠密 keys/values 数组、每 8 槽打包 `control: Vec<U64>`（7-bit 指纹 + EMPTY/DELETED + SWAR 并行匹配）、32-bit dense 索引、7/8 负载上限、tombstone、generation 校验的 `MapSlot`（`find` → `at`/`atMut`/`keyAt`，不提供 `map[key]`），零分配 `KeyView<K>` 查找 | 无编译器 shim（纯 Zeno 泛型方法体） |
| `src/set.zn` | **纯 Zeno** 仅键稠密存储 `Set<T, A = GlobalAllocator>`，复用与 Map 相同的 control word/指纹/7/8 负载/tombstone/generation 设计与零分配 `KeyView<T>` 查询 | 无编译器 shim（纯 Zeno 泛型方法体） |
| `src/box.zn` | 独占堆对象 `Box<T, A = GlobalAllocator>`（字段/方法自动投影到 `.value`，关联函数 `Box.intoInner` 防遮蔽） | `llvm/shimsHost.zn` → `runtime/src/box.zn` |
| `src/shared.zn` | 引用计数共享堆对象 `Shared<T, A = GlobalAllocator>`（自动只读投影到 `.value`，`Shared.clone()` 优先于投影） | `llvm/shimsHost.zn` / 编译器内建降级 |

## 修改注意点

1. **分配器参数约定**：所有拥有型容器统一带泛型参数 `A: Allocator = GlobalAllocator`；带 `In` 后缀的构造器按值接收显式分配器实例；`tryReserve` 返回 `Result<..., AllocError>` 且失败时保持原内容不变。
2. **视图失效与 `MapSlot` 契约**：扩容操作会使指向容器存储的视图与借用失效；`Map.find` 的 `@Ensures(result is Some(slot) ==> self.hasSlot(slot))` 与 `at`/`atMut` 的 `@Requires(self.hasSlot(slot))` 配合 `sema/context.zn` & `sema/lookup.zn` 的槽位事实系统（按注解形参名映射到调用实参名），切勿轻易更改签名或注解格式。`MapSlot` 是不透明 copy 值（含 dense 索引与 map generation），当前以元组类型别名保持旧种子引导兼容。
3. **新增容器方法**：`String`/`Map`/`Set` 为纯 Zeno 实现，直接新增带函数体的方法即可；`String` 依赖的 `Vec.extendFromSlice` 高速批量拷贝由 `shimsCollections.zn::buildVectorShim` 提供。若在 `Vec`/`Box`/`Shared` 中新增无体方法，仍须同步在 `compiler/src/llvm/shimsCollections.zn`（或 `shimsHost.zn`）添加对应 LLVM shim。
4. **快速测试**：`out/bootstrap/zeno test lib/zeno/alloc`（覆盖同级 `tests/` 下的 `vec.zn`、`string.zn`、`map.zn`、`set.zn`）或 `python3 scripts/run_spec_tests.py --compiler out/bootstrap/zeno --category package-tests --filter alloc`。
