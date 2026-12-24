# `compiler/` AI 指南（纯 Zeno 自举编译器 `zeno`）

`compiler/` 是正式的纯 Zeno 编译器包（`Zeno.toml`：`name = "zeno"`, `kind = "application"`, `profile = "hosted"`, 全 `[trust]` 均为 `false` —— 编译器本体不使用 `trust`/`extern "C"`）。前端到后端全部采用扁平 Arena 索引结构，直出确定性文本 LLVM IR（`.ll`）并调用外部 `clang` 编译链接。

## 1. 编译流水线总览

```text
main.zn (CLI 解析与分发)
  ├─ manifest-check ──▶ toml.zn ──▶ manifest.zn
  ├─ package-check  ──▶ toml.zn ──▶ manifest.zn ──▶ driver/dependencyGraph.zn (Zeno.lock / 依赖图)
  ├─ layout-check / incremental-check ──▶ cli/{layoutCmd,incrementalCmd}.zn
  └─ check / api / test / build ──▶ session/run.zn (Compilation Session)
       ├─ session/snapshot.zn (不可变输入快照：清单/锁文件/包图)
       ├─ driver/buildState.zn (P1.1 无变化构建快照提前探针，命中跳过 resolve)
       ├─ driver/packageBuild.zn + cache/packageArtifact.zn (包级独立编译：core→alloc→std→依赖包→应用)
       ├─ driver/queryEngine.zn + cli/checkState.zn (P1.2 函数级查询系统与 check/build 共享缓存)
       ├─ driver/unitPlan.zn + backend/codegenUnits.zn (P1.2/P1.3 稳定单元划分与按需物化)
       1. lex.zn + parse.zn (+ parse/*)         ──▶ ast.zn (AstArena / SourceFile)
       2. resolve.zn (+ resolve/*)              ──▶ hir.zn (ResolvedPackage)
       3. sema.zn (+ sema/*)                    ──▶ hir.zn (HirModule + PublicApiSummary)
       4. lowerMir.zn (+ lowerMir/*)            ──▶ mir.zn (按 HIR 可达性剪枝的 MirModule / lowerHirSubsetToMir)
       5. session/emit.zn + emitLlvm.zn (+ llvm/*) + backend/layoutAbi.zn ──▶ 文本 .ll / 流式 emitLlvmUnitsToFiles
       6. backend/link.zn + driver/buildState.zn ──▶ clang -x ir / 并发单元编译（无 llvm-split）+ ZENO_RUNTIME_LIB
```

## 2. 源码地图

### 2.1 顶层文件（`src/`）

| 文件 | 职责 | 关键导出 |
| --- | --- | --- |
| `main.zn` | CLI 参数解析与子命令分发（`check`/`build`/`test`/`api`/`stats`/`cache`/`manifest-check`/`package-check`/`layout-check`/`incremental-check`） | `main` |
| `diag.zn` | `FileTable`、`Span`、`Diagnostic`、`ErrorCode`、基于标准 `alloc.json.JsonTextWriter` 的文本/JSON Lines 渲染与稳定排序 | `makeError`, `sortDiagnostics`, `diagnosticToJson` |
| `toml.zn` | 独立零依赖 TOML 解析器（供 `manifest`/`dependencyGraph`/`cli` 共用） | `parseToml`, `TomlDocument` |
| `manifest.zn` | `Zeno.toml` 校验（target triple/profile、分配器、panic/oom、`[trust]`） | `parseManifestFile`, `Manifest` |
| `lex.zn` | UTF-8 词法分析器（字节/行/列位置、字符串插值切分、`//!`/`///` 文档注释） | `lexSource`, `TokenKind` |
| `ast.zn` | 扁平 `AstArena` 与所有 AST 节点/类型/模式/语句/声明定义 | `AstArena`, `SourceFile`, `NodeId` |
| `hir.zn` | 跨阶段契约：`ResolvedPackage`、`HirModule`、效果位掩码、`PublicApiSummary`、`hirCanonicalTypeText` | `HirModule`, `ResolvedPackage`, `SemaResult` |
| `stableId.zn` | 稳定跨进程声明/实例标识（`DefId`/`InstanceId`）、纯 Zeno 256 位摘要（`Digest256`）与稳定代码生成分桶 | `Digest256`, `formatDefId`, `formatInstanceId`, `stableUnitBucket` |
| `summaryTypes.zn` | P3.1 `FileSummary` 与 P3.2 `ModuleSummary` 跨进程无 Arena 下标数据结构 | `FileSummary`, `ModuleSummary` |
| `packageArtifactTypes.zn` | 包级独立编译 `PackageArtifact` 8 分节与 `UpstreamLinkSummary` 跨进程数据结构（位于模块 DAG 底层无环共享） | `PackageArtifact`, `PackageObjectManifest`, `UpstreamLinkSummary` |
| `telemetry.zn` | P3.0 原生分阶段编译遥测、JSON/文本格式化与分域落盘（`<buildRoot>/stats/build-last.*` / `<queryRoot>/stats/query-last.*`） | `CompileTelemetry`, `persistScopedTelemetry`, `printLastTelemetry` |
| `mir.zn` | 跨阶段契约：`MirModule`、`MirFunction`、`MirBlock`、Drop/CFG 与发射选项 | `MirModule`, `MirLowerResult`, `LlvmEmitResult` |
| `parse.zn` / `resolve.zn` / `sema.zn` / `lowerMir.zn` / `emitLlvm.zn` | 各阶段对外门面（Facade）与内嵌 `example` 自测 | `parseSource`, `resolvePackage`, `checkAndLowerPackage`, `lowerHirToMir`, `emitLlvmIr` |

### 2.2 内部阶段目录速查（`src/<stage>/`）

- **`src/cache/`**：`codec.zn`（紧凑二进制读写器 `BinWriter`/`BinReader`、48 字节自认证块头、LEB128 变长整数、单段 UTF-8 `StrPool` 与 16 字节 `Hash16Pool`）、`store.zn`（双域 `CacheLayout`：按包 `<pkg>/build/` 增量构建域 + 全局 `~/.zeno/cache/` CLI 查询域、只读上游回退、256 路扇出不可变块存储、`tools.zbin`、`ZOB2` 对象块校验/恢复与 LRU 配额清理）、`packageArtifact.zn`（可复用二进制包产物 `<pkgBuild>/artifact/`，`ZPA1`/`ZPI1` 编解码与接口稳定指纹）、`snapshotStore.zn`（统一纯 Zeno `build`/`check --changed` 二进制快照 `snapshots/*.zsnap` 与跨包多对象库 `ZLN3` 重链）。
- **`src/session/`**：`snapshot.zn`（不可变输入快照：清单/锁文件/依赖图）、`run.zn`（`check`/`build`/`test`/`api` 会话编排、纯 Zeno 无变化构建与检查快照早退、包级独立编译编排、Dev 多单元增量构建、`zeno test` 快照命中早退/失败续跑/报告输出与 `parseUsizeDigits`）、`emit.zn`（`compileProduct` 与 `compileMultiUnitProduct`：子集 MIR → 独立包/多单元 LLVM 发射 → 工具链）。
- **`src/driver/`**：`dependencyGraph.zn`（本地包依赖图、`Zeno.lock` 解析/序列化与传递授权校验，远程依赖报 `E9002`）、`packageBuild.zn`（自底向上包级独立编译 `core`→`runtime`→`alloc`/`std`→本地依赖包；`runtime` 生成接口产物不产对象、链接仍用 `libzeno-runtime.a`；8 分节 `PackageArtifact` 提取、`injectUpstreamArtifactEffects` 闭包包效果注入（含 runtime `@May` 接口效果）、包内连续多编辑 `file-index`/`module-summaries`/`query-*`/`dependency-index` 增量复用与大包多单元 `.zobj` 并行增量编译）、`depIndex.zn`（内存反向桶与迭代 Tarjan SCC 求解器）、`depStore.zn`（按 Key 哈希分桶的懒加载二进制反向依赖索引 `dependency-index/` 与 O(脏分片) delta 补丁）、`queryStore.zn`（`ZQI2` 根索引 + 热冷分离分片 `ZQH2`/`ZQC2` 编解码与按片依赖边提取）、`queryEngine.zn`（纯 Zeno 分片二进制函数级查询系统与 `beginQuerySessionInCache` 包级入口、基于上游 `interfaceFingerprint` 的跨包接口早停、受影响依赖传播、Tarjan SCC 效果早停与零变更 0 字节早退）、`unitPlan.zn`（规范类型反向解析、剔除预编译上游符号、统一支撑根应用与上游库包的单元规划 `planDevCodegenUnits` 与脏单元按需物化 `materializeDirtyDevUnits`）、`buildState.zn`（阶段计时 `elapsed`、`explain`、纯目录遍历构建/检查快照输入发现与纯 Zeno 回执/重链入口）。
- **`src/backend/`**：`reachability.zn`（入口/导出/析构/虚表 + MIR 操作数可达性）、`layoutAbi.zn`（原 `llvm/layout.zn`，类型尺寸/对齐/ABI 布局与 6.2 单元按需传递类型定义头 `prepareUnitTypeDefCache`/`buildUnitTypeDefsHeader`）、`link.zn`（`runToolchain`/`runToolchainUnits`/`compilePackageUnitsToObjectCache` 由纯 Zeno `Executor`/`offload` 并发恢复缓存 object 或运行 `clang -c` 并链接/写入包对象缓存，含 6.3 有序链接输入与产物摘要一致时跳过最终链接 `ZLO1` 回执，绝不加 `-lc++`）、`codegenUnits.zn`（6.1 逻辑 CGU 数量 `16/32/64/128/256` 与 `--jobs` 并发数解耦、模块优先五层稳定分组、大模块子单元拆分、`stripClosureSegments` 闭包同单元归属与纯标准库专属尾单元隔离）。
- **`src/cli/`**：
  - `options.zn`：`CliOptions`、`reportDiagnostics`（`json`→stdout、`text`→stderr）、`formatPublicApi`（`zeno-api 1` 确定性排序）、默认输出路径与文件读写辅助。
  - `testReport.zn`：`TestCaseEntry`/`TestRunReport`、测试名排序、`--report-json` 的 `schemaVersion: 1` 渲染、文本报告渲染与 `.tests` 缓存清单编解码。
  - `checkState.zn`：`check --changed` 编排（接入 `driver/queryEngine.zn`，零外部 Python 子进程）。
  - `cacheCmd.zn`：`zeno cache status` 与 `zeno cache prune [--scope all|build|query] [--max-mb <N>]` 双域磁盘占用检查与 LRU 清理命令。
  - `tomlHelpers.zn`：三引号 TOML 预处理、`expected-error` 标记提取与 JSON 诊断数组组装。
  - `layoutCmd.zn` / `incrementalCmd.zn`：实现 `layout-check` 与 `incremental-check` 结构化检查命令（输出 `schemaVersion: 1` JSON）。
  - `previewCmd.zn` 的 `edits.json` 解析使用标准 `alloc.json.parseJson`，全部 CLI JSON 输出经 `alloc.json.JsonTextWriter`（底层委托 `core.json.JsonWriter`）生成，不再维护编译器专属 JSON 封装、手写转义或扫描器。

- **`src/parse/`**（门面 `parse.zn`）：
  - `cursor.zn`（`Parser` 状态、优先级表、Arena 写入与错误恢复）、`items.zn`（文件/`use`/顶层项）、`stmts.zn`（块/语句/模式）、`expr.zn`（Pratt 表达式/`await`/闭包/插值/`hole`/`match`/`loop`）、`types.zn`（类型/泛型/注解/`-> [mut] T from`）。
  - **关键规则**：`//!` 只能位于文件顶部；`///` 必须写在 `@Annotation` 之前且不能挂在 `use`/块内/文件尾。

- **`src/resolve/`**（门面 `resolve.zn`）：
  - 执行序：`types.zn::discoverBuiltinRoot`（向上最多 16 层找 `lib/zeno/{core,runtime,alloc,std}`）→ `fileSummary.zn`/`moduleSummary.zn`（`<queryRoot>` 下分片二进制 `file-index/` 与 `module-summaries/` 摘要缓存加载与延迟解析；上游包统一通过 `PackageArtifact` 注入）→ `loader.zn`（仅收集 `.zn`、校验小驼峰与大小写冲突、未变更文件跳过 Lex/Parse；`zeno test <dir>` 时额外递归发现同级 `tests/**/*.zn` 作为独立黑盒测试包 `tests`）→ `declIndex.zn`（模块无关声明计划 `collectItemPlans`）→ `imports.zn`（`use` 解析、环检测 `E0103`、拓扑排序）→ `symbols.zn`（全局符号表、`builtinRoleFor`、Prelude、`impl` 目标）→ `scopes.zn`（模块作用域、入口 `main.main` 与 `example`）→ `verify.zn`（`E0201`/`E0202` 名称与可见性，未变更依赖面直接复用 `FileSummary`）。

- **`src/sema/`**（门面 `sema.zn`，依赖图无环，按层收敛）：
  - **状态与基础**：`state.zn`（`SemaState`/`MonoScratch` 代次映射表、`MirPrelowerCache`、`BodyContext`/`FnMeta`/`MethodInfo`/`EffectBound` 等结构）、`support.zn`（诊断、克隆、llvm 符号命名、效果位与模块切换辅助）。
  - **类型层**：`types.zn`（类型驻留/构造/查询与基础类型判断）、`typeOps.zn`（类型替换与泛型成员物化）、`typeInfer.zn`（推导绑定/合一/兼容性）、`typeBounds.zn`（泛型约束与结构化类型模式）、`literals.zn`（字面量降级与数值等级/窄化判断）。
  - **符号与声明辅助**：`symbols.zn`（符号/字段/命名空间查找）、`astTypes.zn`（AST 类型与泛型参数降级、HIR 常量/表达式构造）、`annotations.zn`（注解降级/查询/渲染）、`declChecks.zn`（注解与 `@Layout` 声明校验）、`provenance.zn`（返回来源与 `from`/`returnMode`）。
  - **声明阶段**：`declTypes.zn`（原语合成、类型壳、结构体/枚举/类型别名填充）、`declMembers.zn`（函数/接口方法/`impl`/外部函数/常量/`example` 注册）、`moduleSummarySema.zn`（P3.2 无 Arena 下标 `ModuleSummary` 捕获/恢复与常量求值缓存）、`decls.zn`（`newSemaState`、Pass 1/1.5/2 声明复用编排与 `persistModuleSummariesIfNeeded`）。
  - **函数体与检查**：`expr.zn`（唯一递归 AST→HIR 表达式/语句降级核心，保留全部 `lower*` 入口）、`locals.zn`（作用域、局部绑定与 `BodyContext`）、`ownership.zn`（move 状态快照与局部 place 命名）、`borrow.zn`（视图冲突/NLL）、`method.zn`（方法/接口层次解析、错误转换与迭代元素类型）、`call.zn`（调用参数/泛型检查、move 实参与调用效果记录）、`effectBounds.zn`（`hasSlot` 前后置事实）、`builtins.zn`（内建调用名识别与结果封装）、`patterns.zn`（模式降级）。
  - **单态化、前置可达性与收尾**：`instances.zn`（泛型实例绑定、枚举变体类型与单态实例创建）、`cloneHir.zn`（基于可复用代次映射表 `MonoScratch` 的重分配安全 HIR 克隆，摊销 O(1) 映射重置）、`mono.zn`（单态化与比较/Clone 辅助）、`hirReachability.zn`（P2.2 HIR 前置可达性 `codegenLive`/`semaLive`、按需单态化、可达虚表与只读死代码 `Clone`/`Hash` 校验）、`dropEffects.zn`（仅对 `semaLive` 函数执行清理效果降级，结合 `DropTypeSummaryCache` 析构类型索引/摘要缓存与 `analyzeDropFlow` 批量 BitSet 数据流分析，并在 build 模式下通过 `MirPrelowerCache` 复用已降级 MIR 给后端）、`effects.zn`（调用图效果不动点与接口 `@May` 上界）、`contractFacts.zn`（线性合同事实规范化/蕴含/冲突证明）、`contracts.zn`（合同语句遍历与 `@Requires`/`@Ensures` 检查）、`signatures.zn`（规范签名与效果文本）、`canonicalSummary.zn`（`PublicApiSummary` 构造）、`finalize.zn`（`completePackage`、`example` 收尾与诊断排序）。
  - **重要约束**：跨阶段契约仍由 `sema.zn` 只导出 `checkAndLowerPackage`/`prepareDeclarations`/`finishPackage`；`expr.zn` 之外模块不得调用递归降级函数，新增依赖须保持上述分层方向无环。

- **`src/lowerMir/`**（门面 `lowerMir.zn`，含 `lowerHirToMirWithCache`/`lowerHirSubsetToMirWithCache` 复用预降级 MIR）：
  - `context.zn`（`MirLowerContext`、Drop 作用域栈、CFG 原语）、`driver.zn`（单函数降级与 `zeno test` 入口 `synthesizeTestHarness`）、`dropFlow.zn`（`DropFlowAnalysis` 批量 BitSet 多 Flag 数据流分析，保留常量 Bool 分支裁剪与 `.Drop` 正常边/cleanup 边差异）、`control.zn`（`let`/控制流/3 种 `for` 形态/`?` 与退出清理边）、`expr.zn`（运算/短路/调用/聚合）、`places.zn`（`MirPlace` 自动投影、操作数与模式匹配）、`verify.zn`（CFG/调用边验证；可达性在 `backend/reachability.zn`）。
  - **关键标记**：`MirLocal.borrowPosition` 与 `MirLocal.passByPtr` 由本阶段设置并由 `llvm/` 消费。

- **`src/llvm/`**（门面 `emitLlvm.zn`）：
  - `state.zn`（`LlvmEmitter` 与符号/声明缓存；标准库容器为纯 Zeno 实现）、`genericShare.zn`（P7.4 泛型代码膨胀优化：`Vec<T>` 轻量访问器直降分类与基于 `GenericCodegenKey` 的布局/对齐/ABI/析构/结构填充等价代码共享 `zeno.gshare.<hash>`）、`runtimeAbi.zn`（`@.str.N` 池、`static`、从 runtime 接口 HIR 生成 `declare`（单一模块与多单元）与 panic/oom info、`extern "C"` 与 `@Export` 去重、vtable）、`shimsHelpers.zn` / `shimsCollections.zn` / `shimsHost.zn` / `shimsRaw.zn`（内建集合与 `core.raw` 原语 IR shim）、`operands.zn` / `statements.zn` / `terminators.zn` / `functions.zn`（IR 指令、溢出检查、`Vec<T>.{len,isEmpty,capacity,view,viewMut}` 调用点直降、Drop 与原生 `@main` + `@runtime.env.init`）。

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
| `E9002`–`E9009` | staged（自举后项） | 远程依赖、`panic=unwind`、失败入口函数值、C 包装生成、自动派生调试输出、借用调用约定函数值 |

## 4. 架构不变量与高频避坑点

1. **扁平 Arena 重分配安全**：向 `Vec` 扩容前必须先拷贝读取出的字段值，切勿跨 `addExpr`/`addPattern`/`push` 保持对旧槽位的借用（参见 `sema/mono.zn`）。
2. **硬编码结构体布局四方同步**：`llvm/state.zn` 中的集合 LLVM 结构体常量必须与 `lib/zeno/runtime/src/*.zn` 的 `@Layout(C)` 字段顺序（`runtime.sys.types` 与 `std` 共享）及 `tests/runtime/include/*.h` 逐字段一致；所有运行时符号均为 `runtime.<mod>.<name>`。
3. **绝对确定性（双不动点）**：所有模块遍历、符号/API 输出、临时寄存器与诊断排序必须确定性；禁止依赖哈希顺序或绝对路径；LLVM IR 使用 opaque pointers（`ptr`）。
4. **字符串字面量双大括号**：在 `.zn` 中拼写 LLVM IR 或 JSON 时，字面 `{` / `}` 必须双写为 `{{` / `}}`。
5. **CLI 退出码契约**：`0` 成功、`1` 检查/构建/测试失败、`2` CLI 参数错误、`3` ICE（见 [docs/CLI_CONTRACT.md](../docs/CLI_CONTRACT.md)）。

## 5. 快速验证命令

```sh
# L1：日常单趟自验证（构建 out/dev/zeno + 反向 check compiler + 46/46 编译器自测）
scripts/dev_verify.sh
scripts/dev_verify.sh --self-build            # 额外验证新编译器自发射 LLVM IR
scripts/dev_verify.sh --spec --category compile-fail --filter <keyword>

# 查看并语法校验生成的 LLVM IR
out/dev/zeno build path/to/case.zn --emit llvm-ir -o out/dev/case.ll
/opt/homebrew/opt/llvm@23/bin/clang -x ir -fsyntax-only out/dev/case.ll

# L2：完整双不动点 + 编译器自测 + 全量 89/89 验收（产出 out/bootstrap/zeno）
scripts/verify_bootstrap.sh
```
