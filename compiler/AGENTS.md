# `compiler/` AI 指南（纯 Zeno 自举编译器 `zeno`）

`compiler/` 是正式的纯 Zeno 编译器包（`Zeno.toml`：`name = "zeno"`, `kind = "application"`, `profile = "hosted"`, 全 `[trust]` 均为 `false` —— 编译器本体不使用 `trust`/`extern "C"`）。共 56 个 `.zn` 文件（14 个顶层文件 + 6 个内部阶段目录），前端到后端全部采用扁平 Arena 索引结构，直出确定性文本 LLVM IR（`.ll`）并调用外部 `clang` 编译链接。

## 1. 编译流水线总览

```text
main.zn (CLI 分发)
  ├─ manifest-check ──▶ toml.zn ──▶ manifest.zn
  ├─ package-check  ──▶ toml.zn ──▶ manifest.zn ──▶ package.zn (Zeno.lock / 依赖图)
  ├─ layout-check / incremental-check ──▶ cli/{layoutCmd,incrementalCmd}.zn
  └─ check / api / test / build
       1. lex.zn + parse.zn (+ parse/*)         ──▶ ast.zn (AstArena / SourceFile)
       2. resolve.zn (+ resolve/*)              ──▶ hir.zn (ResolvedPackage)
       3. sema.zn (+ sema/*)                    ──▶ hir.zn (HirModule + PublicApiSummary)
       4. lowerMir.zn (+ lowerMir/*)            ──▶ mir.zn (MirModule)
       5. emitLlvm.zn (+ llvm/*)                ──▶ 文本 .ll (内建 shim + runtime.* 声明)
       6. cli/options.zn::runToolchain          ──▶ clang -x ir + ZENO_RUNTIME_LIB
```

## 2. 源码地图（顶层 + 6 个内部阶段）

### 2.1 顶层文件（`src/`）

| 文件 | 职责 | 关键导出 |
| --- | --- | --- |
| `main.zn` | CLI 入口与子命令分发（`check`/`build`/`test`/`api`/`manifest-check`/`package-check`/`layout-check`/`incremental-check`） | `main` |
| `diag.zn` | `FileTable`、`Span`、`Diagnostic`、`ErrorCode`（`E0001`–`E9003`）、文本/JSON Lines 渲染与稳定排序 | `makeError`, `sortDiagnostics`, `diagnosticToJson` |
| `toml.zn` | 独立零依赖 TOML 解析器（供 `manifest`/`package`/`cli` 共用） | `parseToml`, `TomlDocument` |
| `manifest.zn` | `Zeno.toml` 校验（target triple/profile、分配器、panic/oom、`[trust]`） | `parseManifestFile`, `Manifest` |
| `package.zn` | 本地包依赖图、`Zeno.lock` 解析/序列化与传递授权校验（远程依赖报 `E9002`） | `checkPackage`, `parseLockfileText` |
| `lex.zn` | UTF-8 词法分析器（字节/行/列位置、字符串插值切分、`//!`/`///` 文档注释） | `lexSource`, `TokenKind` |
| `ast.zn` | 扁平 `AstArena` 与所有 AST 节点/类型/模式/语句/声明定义 | `AstArena`, `SourceFile`, `NodeId` |
| `hir.zn` | 跨阶段契约：`ResolvedPackage`、`HirModule`、效果位掩码、`PublicApiSummary` | `HirModule`, `ResolvedPackage`, `SemaResult` |
| `mir.zn` | 跨阶段契约：`MirModule`、`MirFunction`、`MirBlock`、Drop/CFG 与发射选项 | `MirModule`, `MirLowerResult`, `LlvmEmitResult` |
| `parse.zn` / `resolve.zn` / `sema.zn` / `lowerMir.zn` / `emitLlvm.zn` | 各阶段对外门面（Facade）与内嵌 `example` 自测 | `parseSource`, `resolvePackage`, `checkAndLowerPackage`, `lowerHirToMir`, `emitLlvmIr` |

### 2.2 内部阶段目录速查（`src/<stage>/`）

- **`src/cli/`**（4 文件）：
  - `options.zn`：`CliOptions`、`reportDiagnostics`（`json`→stdout、`text`→stderr）、`formatPublicApi`（`zeno-api 1` 确定性排序）、`resolveClangPath`（`--clang` → `ZENO_LLVM_CLANG` → `clang`）、`resolveRuntimeLibrary`（`ZENO_RUNTIME_LIB` → `ZENO_STAGE0_RUNTIME_LIB` → `ZENO_STAGE0_RUNTIME_HOSTED`）、`runToolchain`（仅当 `runtimePath` 含 `"stage0"` 时加 `-lc++`，纯 Zeno 链接绝不加 `-lc++`）。
  - `tomlHelpers.zn`：三引号 TOML 预处理、`expected-error` 标记提取与 JSON 组装。
  - `layoutCmd.zn` / `incrementalCmd.zn`：实现 `layout-check` 与 `incremental-check` 结构化检查命令（输出 `schemaVersion: 1` JSON）。

- **`src/parse/`**（5 文件，门面 `parse.zn`）：
  - `cursor.zn`（`Parser` 状态、优先级表、Arena 写入与错误恢复）、`items.zn`（文件/`use`/顶层项）、`stmts.zn`（块/语句/模式）、`expr.zn`（Pratt 表达式/`await`/闭包/插值/`hole`/`match`/`loop`）、`types.zn`（类型/泛型/注解/`-> [mut] T from`）。
  - **关键规则**：`//!` 只能位于文件顶部；`///` 必须写在 `@Annotation` 之前且不能挂在 `use`/块内/文件尾。

- **`src/resolve/`**（6 文件，门面 `resolve.zn`）：
  - 执行序：`types.zn::discoverBuiltinRoot`（向上最多 16 层找 `lib/zeno/{core,alloc,std}`）→ `loader.zn`（仅收集 `.zn`、校验小驼峰与大小写冲突；`zeno test <dir>` 时额外递归发现同级 `tests/**/*.zn` 作为独立黑盒测试包 `tests`）→ `imports.zn`（`use` 解析、环检测 `E0103`、拓扑排序）→ `symbols.zn`（全局符号表、`builtinRoleFor`、Prelude、`impl` 目标）→ `scopes.zn`（模块作用域、入口 `main.main` 与 `example`）→ `verify.zn`（`E0201`/`E0202` 名称与可见性）。

- **`src/sema/`**（11 文件，门面 `sema.zn`，体量最大 ~14.4k 行）：
  - **6-Pass 流水线**：
    1. `decls.zn`：合成原语与全模块类型壳（防前向引用）；
    2. `decls.zn` + `annotations.zn`：补全结构体/枚举/接口/实现/函数/常量，校验注解与 `@Layout`；
    3. `body.zn`（4,972 行）+ `context.zn` + `lookup.zn`：函数体与常量降级、类型推导统一、所有权 move、借用/视图/NLL、`from` 来源路径、`MapSlot` 事实与 `trust`；
    4. `mono.zn`：工作队列驱动的泛型单态化与重分配安全 HIR 克隆；
    5. `effects.zn`：调用图单调不动点效果传播（跳过 `builtin` 模块检查）、接口 `@May` 封闭世界检查、线性合同事实蕴含/冲突证明；
    6. `api.zn`：`PublicApiSummary`、`example` 收尾与诊断排序。
  - 辅助文件：`state.zn`（`SemaState`/`BodyContext`/`FnMeta`/效果掩码）、`types.zn`（类型驻留/替换/合一/自动投影）、`symbols.zn`（符号与 AST 类型降级、`@Export` 提取）。
  - **`body.zn` 快速跳转**：表达式与枚举（`lowerEnumVariantValue` / `lowerExpr` / `lowerNameExpr` / `lowerFieldValueExpr` / `lowerBinaryExpr`）→ 传播/异步/访问（`lowerTryExpr` / `lowerAwaitExpr` / `lowerAccessExpr`）→ 闭包与字面量（`lowerClosureExpr` / `lowerStructLiteralExpr` / `lowerTableLiteralExpr`）→ 调用链（`lowerBuiltinFunctionCall` / `lowerDirectFunctionCall` / `lowerMethodCallWithInfo` / `lowerIndirectCall` / `lowerCallWithCalleeAndGenerics`）→ 控制流与语句（`lowerIfExpr` / `lowerMatchExpr` / `lowerLoopExpr` / `lowerBlockExpr` / `lowerStatementInto`）→ 入口（`lowerPendingBodies` / `lowerPendingConsts`）。

- **`src/lowerMir/`**（5 文件，门面 `lowerMir.zn`）：
  - `context.zn`（`MirLowerContext`、Drop 作用域栈、CFG 原语）、`driver.zn`（单函数降级与 `zeno test` 入口 `synthesizeTestHarness`）、`control.zn`（`let`/控制流/3 种 `for` 形态/`?` 与退出清理边）、`expr.zn`（运算/短路/调用/聚合）、`places.zn`（`MirPlace` 自动投影、操作数与模式匹配）。
  - **关键标记**：`MirLocal.borrowPosition` 与 `MirLocal.passByPtr` 由本阶段设置并由 `llvm/` 消费。

- **`src/llvm/`**（11 文件，门面 `emitLlvm.zn`）：
  - `state.zn`（`LlvmEmitter` 与**硬编码结构体 LLVM 类型常量** `stringBufferLlvm` / `vectorLlvm` / `hashMapLlvm` / `boxLlvm` / `commandStateLlvm`）、`layout.zn`（类型字符串与尺寸/对齐）、`runtimeAbi.zn`（`@.str.N` 池、`static`、`runtime.*` 声明、`extern "C"` 与 `@Export` 去重、vtable）、`shimsHelpers.zn` / `shimsCollections.zn` / `shimsHost.zn` / `shimsRaw.zn`（内建标准库与 `core.raw` 42 原语 IR shim）、`operands.zn` / `statements.zn` / `terminators.zn` / `functions.zn`（IR 指令、溢出检查、Drop 与原生 `@main` + `@runtime.env.init`）。

## 3. 诊断错误码速查（权威定义见 `src/diag.zn`）

| 区间 | 所属阶段 | 主要错误码 |
| --- | --- | --- |
| `E0001`–`E0004` | `lex` / `parse` | 非法字符、未闭合、缺符号、非法语法（含文档注释错位） |
| `E0102`–`E0103` | `resolve` | 找不到模块/非法小驼峰段、循环 `use` 依赖图 |
| `E0201`–`E0203` | `resolve` | 未定义名、不可见（`private`/`pkg`）、重复声明/仅大小写不同模块 |
| `E0301`, `E0304`–`E0313` | `sema` / `api` | 类型不匹配、有损转换、`@NoAlloc`/`@NoPanic`/`@Pure`/`@NoBlock`、契约、注解、`hole`、`Zeno.api` 不一致、接口效果超限 |
| `E0401`–`E0406` | `sema` (ownership) | 移动后使用、遗漏 `move`、重复初始化、未初始化、聚合不完整、非法 `destroy` |
| `E0501`–`E0507` | `sema` (views) | 借用/别名冲突、局部视图逃逸、视图入可逸出字段、缺 `mut`、返回来源超 `from`、非法 `from`、跨 `await` 持视图 |
| `E0601`–`E0602` | `sema` (generics) | 泛型约束不满足、不支持 `dyn` 动态派发 |
| `E0701`–`E0704` | `sema` (trust/FFI) | 缺 `trust` 块、缺 `Zeno.toml` 授权、非法外部 ABI、非法 `@Layout` |
| `E0801`–`E0803` | `sema` (const) | 非法 `static` 初始化、编译期求值失败、非法 `const` 操作 |
| `E0901`–`E0902` | `lowerMir` / `llvm` / `cli` | MIR 验证失败、代码生成或 `clang` 工具链失败 |
| `E1001`–`E1004` | `manifest` / `package` | 未知字段、非法配置、包身份不匹配、非法依赖路径 |
| `E9001`–`E9003` | staged（自举后项） | `async` 降级（`E9001`）、远程依赖（`E9002`）、`panic=unwind`（`E9003`） |

## 4. 架构不变量与高频避坑点

1. **扁平 Arena 重分配安全**：向 `Vec` 扩容前必须先拷贝读取出的字段值，切勿跨 `addExpr`/`addPattern`/`push` 保持对旧槽位的借用（参见 `sema/mono.zn`）。
2. **硬编码结构体布局四方同步**：`llvm/state.zn` 中的集合/宿主 LLVM 结构体常量必须与 `runtime/src/*.zn` 的 `@Layout(C)` 字段顺序及 `tests/runtime/include/*.h` 逐字段一致；所有运行时符号均为 `runtime.<mod>.<name>`（绝不出现 `zeno_stage0_*`）。
3. **绝对确定性（双不动点）**：所有模块遍历、符号/API 输出、临时寄存器与诊断排序必须确定性；禁止依赖哈希顺序或绝对路径；LLVM IR 使用 opaque pointers（`ptr`）。
4. **字符串字面量双大括号**：在 `.zn` 中拼写 LLVM IR 或 JSON 时，字面 `{` / `}` 必须双写为 `{{` / `}}`。
5. **冷启动兼容提醒**：在 `compiler/` 自身源码中使用新语法或新标准库方法前，须确认 `archive/stage0/`（`zeno0`）也能编译它，否则 `--from-stage0` 会断裂。
6. **CLI 退出码契约**：`0` 成功、`1` 检查/构建/测试失败、`2` CLI 参数错误、`3` ICE（见 [docs/CLI_CONTRACT.md](../docs/CLI_CONTRACT.md)）。

## 5. 快速验证命令

```sh
# 用已有零 C++ 编译器编译新版编译器（单次快速迭代）
ZENO_RUNTIME_LIB=out/bootstrap/libzeno-runtime2.a \
  out/bootstrap/zeno2 build compiler --release -o out/dev/zeno-next

# 查看并语法校验生成的 LLVM IR
out/dev/zeno-next build path/to/case.zn --emit llvm-ir -o out/dev/case.ll
/opt/homebrew/opt/llvm@22/bin/clang -x ir -fsyntax-only out/dev/case.ll

# 按分类/关键词快速回归
ZENO_RUNTIME_LIB=out/bootstrap/libzeno-runtime2.a \
  python3 scripts/run_spec_tests.py --compiler out/dev/zeno-next --category compile-fail --filter <keyword>

# 完整双不动点 + 全量 84/84 验收
scripts/verify_bootstrap.sh --seed out/bootstrap/zeno2 --seed-runtime out/bootstrap/libzeno-runtime2.a
```
