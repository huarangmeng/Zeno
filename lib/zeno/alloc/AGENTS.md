# `lib/zeno/alloc/` AI 指南（拥有型堆容器库 `alloc`）

`alloc`（`Zeno.toml`：`profile = "freestanding"`, `allocator.default = false`, `panic.strategy = "trap"`, 全 `[trust] = false`）定义具备明确分配与释放边界的拥有型容器。除 `vec.zn` 中少量纯 Zeno 辅助方法外，其余均为**内建声明**，由 `compiler/src/llvm/shimsCollections.zn`（及 `shimsHost.zn`）降级到 `runtime/src/{vec,string,map,box,alloc}.zn`。

## 模块清单（6 个 `.zn` 文件）

| 文件 | 类型与职责 | 对应编译器 shim / 运行时模块 |
| --- | --- | --- |
| `src/vec.zn` | `Vec<T, A = GlobalAllocator>`、`Buffer = Vec<U8>`（`at`/`atMut`/`get`/`push`/`pop`/`replaceAt`/`sort`/`sortBy` 等） | `llvm/shimsCollections.zn::buildVectorShim` → `runtime/src/vec.zn` |
| `src/string.zn` | 拥有型 UTF-8 `String<A = GlobalAllocator>`（实现 `FormatSink`、`view()`/`push`/`pushChar`/`pushFormat`/`fromUtf8`） | `llvm/shimsCollections.zn::buildStringShim` → `runtime/src/string.zn` |
| `src/map.zn` | 开放寻址 `Map<K, V, A = GlobalAllocator>` + 零分配 `KeyView<K>` 查找 + 两步句柄 `MapSlot`（`find` → `at`/`atMut`/`keyAt`，不提供 `map[key]`） | `llvm/shimsCollections.zn::buildMapShim` → `runtime/src/map.zn` |
| `src/set.zn` | 开放寻址 `Set<T, A = GlobalAllocator>`（基于 `KeyView<T>` 零分配查询） | `llvm/shimsCollections.zn` → `runtime/src/map.zn` (`runtime.set.*`) |
| `src/box.zn` | 独占堆对象 `Box<T, A = GlobalAllocator>`（字段/方法自动投影到 `.value`，关联函数 `Box.intoInner` 防遮蔽） | `llvm/shimsHost.zn` → `runtime/src/box.zn` |
| `src/shared.zn` | 引用计数共享堆对象 `Shared<T, A = GlobalAllocator>`（自动只读投影到 `.value`，`Shared.clone()` 优先于投影） | `llvm/shimsHost.zn` / 编译器内建降级 |

## 修改注意点

1. **分配器参数约定**：所有拥有型容器统一带泛型参数 `A: Allocator = GlobalAllocator`；带 `In` 后缀的构造器按值接收显式分配器实例；`tryReserve` 返回 `Result<..., AllocError>` 且失败时保持原内容不变。
2. **视图失效与 `MapSlot` 契约**：扩容操作会使指向容器存储的视图与借用失效；`Map.find` 的 `@Ensures(result is Some(slot) ==> self.hasSlot(slot))` 与 `at`/`atMut` 的 `@Requires(self.hasSlot(slot))` 配合 `sema/context.zn` & `sema/lookup.zn` 的槽位事实系统，切勿轻易更改签名或注解格式。
3. **新增容器方法**：若在 `alloc` 中新增无体方法，必须同步在 `compiler/src/llvm/shimsCollections.zn`（或 `shimsHost.zn`）添加对应 LLVM shim，否则生成 IR 时会产生未定义符号链接错误。
4. **快速测试**：`out/bootstrap/zeno test lib/zeno/alloc`（覆盖同级 `tests/` 下的 `vec.zn`、`string.zn`、`map.zn`）或 `python3 scripts/run_spec_tests.py --compiler out/bootstrap/zeno --category package-tests --filter alloc`。
