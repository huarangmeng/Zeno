# `lib/zeno/` AI 指南（内建标准库与运行时 `core` / `runtime` / `alloc` / `std`）

`lib/zeno/` 存放编译器自动发现并加载的 4 个内建包（`compiler/src/resolve/types.zn::discoverBuiltinRoot` 自动向上搜索 `lib/zeno/{core,runtime,alloc,std}`）。采用四层能力隔离设计：

| 包 | 目标 Profile | 依赖 | 角色 | 子指南 |
| --- | --- | --- | --- | --- |
| `core` | `freestanding` | 无堆、无 OS | 原语接口、视图切片、字符解析、SHA-256、内存/裸指针原语 | [core/AGENTS.md](core/AGENTS.md) |
| `runtime` | `hosted` | `core` | 纯 Zeno 宿主运行时（`sys/` 平台适配、`runtime.<mod>.<name>` C ABI、`@May` 接口效果） | [runtime/AGENTS.md](runtime/AGENTS.md) |
| `alloc` | `freestanding` | `core`（显式分配器） | 拥有型容器（`Vec`/`String`/`Map`/`Set`/`Box`/`Shared`） | [alloc/AGENTS.md](alloc/AGENTS.md) |
| `std` | `hosted` | `core` + `alloc` + `runtime` | 宿主 IO、缓冲流与内存游标、文件系统、路径、进程、环境、时间、线程、同步、任务 | [std/AGENTS.md](std/AGENTS.md) |

## 1. 纯 Zeno 实现 vs 编译器原语

阅读或修改 `lib/zeno/` 时，**先区分该函数是带函数体的纯 Zeno 实现、`runtime` 导出接口，还是编译器原语声明**：

- **纯 Zeno 实现（直接改 `.zn` 即可生效）**：
  - `core`: `char.zn`（大部分）、`hash.zn`（`Sha256` 完整实现）、`option.zn`、`result.zn`、`slice.zn`（部分文本/切片方法）
  - `runtime`: 全部 `src/*.zn` 与 `src/sys/*.zn` 均为纯 Zeno 实现，通过 `@Export("runtime.<mod>.<name>")` + `@Abi(C)` 导出 C ABI
  - `alloc`: `Vec`、`String`、`Map`、`Set`、`Box` 和 `Shared` 的分配、元素操作与析构由库实现；编译器保留内建容器的下标和投影语义。
  - `std`: `path.zn`（`PathBuf` 完整纯词法实现）、`buffered.zn`（缓冲读写、内存游标与流复制）以及直接 `use runtime.*` 的宿主模块
- **编译器原语 / ABI 声明**：
  - `core/src/raw.zn`（编译器原语 + `runtime.env.init` bootstrap 绑定）、`core/src/mem.zn` → 由 `compiler/src/llvm/shimsRaw.zn` 等降级
  - `core/src/alloc.zn` 与 `core/src/panic.zn` 保留低频 bootstrap `@Export trust extern "C"` 绑定（`runtime.alloc.*`、`runtime.task.wake`、`runtime.panic.*`），供编译器生成代码与 `core` 自身解析无环依赖
  - `std` 不再声明或包装宿主 extern；直接导入 `runtime.*` 与 `runtime.sys.types` 共享 `@Layout(C)` 类型

## 2. 预导入（Prelude）与身份规则

- 编译器在 `compiler/src/resolve/symbols.zn` 中固定绑定 Prelude 与 `HirBuiltinTypeRole`（含 `Option`/`Result`/`Slice`/`MutSlice`/`Text`/`Bytes`/`MutBytes`/`Array`/`Table`/`panic` 与常用接口；启用 `alloc` 的目标另预导入 `String`/`Vec`/`Buffer`/`Box`/`Shared`）。
- 权威设计约定见 [docs/STDLIB.md](../../docs/STDLIB.md)。

## 3. 修改标准库 API 的同步检查清单

1. **新增或修改编译器原语声明**：同步检查 `compiler/src/llvm/shims*.zn`（方法名/参数顺序/返回类型匹配）。新增或修改 `runtime.*` 导出时同步 `lib/zeno/runtime/src/*.zn`，其 `@May` 接口效果在包级接口产物中作为权威效果承诺。
2. **新增需要编译器特殊感知的类型**：同步更新 `compiler/src/resolve/symbols.zn::builtinRoleFor`、`compiler/src/hir.zn::HirBuiltinTypeRole` 与 `compiler/src/llvm/layout.zn`。
3. **契约与注解**：`lib/zeno/` 里的 `@Pure`/`@NoAlloc`/`@NoPanic`/`@Total`/`@May`/`@Requires`/`@Ensures` 会直接被调用方的效果检查器与事实证明器消费（例如 `Text.startsWith` 的 `@Ensures` 证明 `Text.dropFirst` 不越界）。
4. **文档注释风格**：`lib/zeno/` 统一采用英文 `//!` 模块文档与 `///` 声明文档（且 `///` 写在 `@Annotation` 之前）。
5. **验收**：修改后可直接运行包级 `zeno test lib/zeno/{core,runtime,alloc,std}`（`freestanding` 库包会自动以 hosted + abort 模式运行测试 harness；包内 `src/` 的 `example` 为白盒单测，同级 `tests/**/*.zn` 为黑盒测试），并跑 `python3 scripts/run_spec_tests.py --compiler out/bootstrap/zeno --category package-tests` 与完整双不动点自举。
