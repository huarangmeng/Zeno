# `lib/zeno/` AI 指南（内建标准库 `core` / `alloc` / `std`）

`lib/zeno/` 存放编译器自动发现并加载的 3 个内建标准库包（`compiler/src/resolve/types.zn::discoverBuiltinRoot` 自动向上搜索 `lib/zeno/{core,alloc,std}`）。共 30 个 `.zn` 文件，采用三层能力隔离设计：

| 包 | 目标 Profile | 依赖 | 文件数 | 角色 | 子指南 |
| --- | --- | --- | --- | --- | --- |
| `core` | `freestanding` | 无堆、无 OS | 13 | 原语接口、视图切片、字符解析、SHA-256、内存/裸指针原语 | [core/AGENTS.md](core/AGENTS.md) |
| `alloc` | `freestanding` | `core`（显式分配器） | 6 | 拥有型容器（`Vec`/`String`/`Map`/`Set`/`Box`/`Shared`） | [alloc/AGENTS.md](alloc/AGENTS.md) |
| `std` | `hosted` | `core` + `alloc` + OS | 11 | 宿主 IO、缓冲流与内存游标、文件系统、路径、进程、环境、时间、线程、同步、任务 | [std/AGENTS.md](std/AGENTS.md) |

## 1. 纯 Zeno 实现 vs 编译器/运行时降级声明

阅读或修改 `lib/zeno/` 时，**先区分该函数是带函数体的纯 Zeno 实现，还是无函数体的内建声明**：

- **纯 Zeno 实现（直接改 `.zn` 即可生效）**：
  - `core`: `char.zn`（大部分）、`hash.zn`（`Sha256` 完整实现）、`option.zn`、`result.zn`、`slice.zn`（部分文本/切片方法）
  - `alloc`: `vec.zn`（少量辅助方法）、`string.zn`（基于 `Vec<U8, A>` 的 UTF-8 字符串）、`map.zn`（SwissTable 风格泛型哈希表）、`set.zn`（泛型哈希集合）
  - `std`: `path.zn`（`PathBuf` 完整纯词法实现）、`buffered.zn`（缓冲读写、内存游标与流复制）、`time.zn` / `process.zn`（部分方法）
- **无函数体的内建声明（编译器识别身份并在后端生成 shim 或调用 `runtime/`）**：
  - `core/src/raw.zn`（42 个原语）、`core/src/mem.zn` → 由 `compiler/src/llvm/shimsRaw.zn` 降级
  - `alloc/src/{vec,box,shared}.zn` → 由 `compiler/src/llvm/shimsCollections.zn` + `shimsHost.zn` 降级至 `runtime/src/{vec,box,alloc}.zn`（`String.pushFormat` 的基础类型格式化仍走最小编译器 shim 桥接）
  - `std/src/{io,fs,env,process,time,thread,sync,task,os}.zn` → 由 `compiler/src/llvm/shimsHost.zn` 降级至 `runtime/src/{io,fs,env,proc,time,thread,sync,task}.zn`

## 2. 预导入（Prelude）与身份规则

- 编译器在 `compiler/src/resolve/symbols.zn` 中固定绑定 Prelude 与 `HirBuiltinTypeRole`（含 `Option`/`Result`/`Slice`/`MutSlice`/`Text`/`Bytes`/`MutBytes`/`Array`/`Table`/`panic` 与常用接口；启用 `alloc` 的目标另预导入 `String`/`Vec`/`Buffer`/`Box`/`Shared`）。
- 权威设计约定见 [docs/STDLIB.md](../../docs/STDLIB.md)。

## 3. 修改标准库 API 的同步检查清单

1. **新增或修改无函数体声明**：同步检查 `compiler/src/llvm/shims*.zn`（方法名/参数顺序/返回类型匹配）以及 `runtime/src/*.zn`（如涉及新运行时符号）。
2. **新增需要编译器特殊感知的类型**：同步更新 `compiler/src/resolve/symbols.zn::builtinRoleFor`、`compiler/src/hir.zn::HirBuiltinTypeRole` 与 `compiler/src/llvm/layout.zn`。
3. **契约与注解**：`lib/zeno/` 里的 `@Pure`/`@NoAlloc`/`@NoPanic`/`@Total`/`@Requires`/`@Ensures` 会直接被调用方的效果检查器与事实证明器消费（例如 `Text.startsWith` 的 `@Ensures` 证明 `Text.dropFirst` 不越界）。
4. **文档注释风格**：`lib/zeno/` 统一采用英文 `//!` 模块文档与 `///` 声明文档（且 `///` 写在 `@Annotation` 之前）。
5. **验收**：修改后可直接运行包级 `zeno test lib/zeno/{core,alloc,std}`（`freestanding` 库包会自动以 hosted + abort 模式运行测试 harness；包内 `src/` 的 `example` 为白盒单测，同级 `tests/**/*.zn` 为黑盒测试），并跑 `python3 scripts/run_spec_tests.py --compiler out/bootstrap/zeno --category package-tests` 与完整双不动点自举。
