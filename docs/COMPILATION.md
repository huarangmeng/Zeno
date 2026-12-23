# 编译、增量与缓存

## 工作模式

| 请求 | 必须完成 | 默认产物 |
| --- | --- | --- |
| `zeno check` | 解析、名字解析、类型和契约检查、访问与必要的控制流验证，比对 `Zeno.api` | 摘要与诊断，无目标代码或链接 |
| `zeno build` | Dev 模式按需生成变更单元、复用不变对象、必要时链接 | `out/dev/` 下的最终产物 |
| `zeno build --release` | 使用 clang `-Oz` 优化可达代码、消除不可达项、检查目标 ABI | `out/release/` 下的最终产物 |
| `zeno test --affected` | 计算测试与示例的受影响闭包，独立构建测试入口 | 测试结果，不混入生产对象 |

命令为前端与驱动的接口约定。Dev 优先低延迟生成代码，限制内联和重复特化，默认关闭全程序优化。Release 使用 LLVM `-Oz` 做优化，跨模块优化必须能解释构建代价。两种模式共用语义、布局约束、清理与错误行为。没有变化且最终产物有效时，跳过代码生成和链接。只有输出缺失则尽量从已验证对象重新链接。

## 按读取关系失效

1. 读取清单、锁文件、目标和授权，形成不可变快照。解析改动文件的声明，按包、模块和声明身份定位函数，源码偏移不作为跨快照身份。
2. 公开摘要包含签名、可见性、访问方式、泛型能力、实现选择、布局与 ABI、常量、规范化契约、规范化来源（含按默认规则补全的来源）、推导效果和未知项，与提交的 `Zeno.api` 内容一致。包内另有 `pkg` 摘要。文档、示例和函数体单独记录。源码位置单独更新，防止复用失效的诊断位置。
3. 先验证变更函数及其递归组。记录检查器、常量求值器和后端实际读取的项，包括候选集、负查找、内联体、特化体、目标布局和优化事实。只沿变化的输出继续传播。并行任务不能依赖线程完成顺序分配公开身份。
4. 代码生成按实际需要组合相邻函数，批量生成可复用对象。单个声明修改允许重新发射其所在分组，不能借此强制重查全包。泛型实例由规范化实参和实现身份去重。发布链接只选择可达实例、运行时入口和显式导出。

| 改动 | 必须更新 | 可复用 |
| --- | --- | --- |
| 仅私有实现改变，摘要稳定 | 实现和读取过函数体的消费者 | 普通调用方检查结果 |
| `from a` 扩至 `from a, b`、删除 `from` 使默认来源变宽，或 `view struct` 改为 `mut view struct` | 返回视图或借用的调用者及后续传播链，`Zeno.api` 须更新 | 无关使用者 |
| 可能分配变为真 | 受影响调用链的效果与硬约束；公开函数须更新 `Zeno.api` | 不读取该效果的独立主体 |
| 泛型实参改变 | 该实例的透明效果与依赖它的硬约束 | 其他实例 |
| `const fun` 体变化 | 重新求值，结果变化后再更新值消费者 | 只依赖未变结果的项 |
| 布局或 ABI 变化 | 读取布局的常量、桥接、调用约定和受影响对象 | 与目标布局无关的检查结果 |
| 仅文档或示例变化 | 上下文索引、示例测试和位置 | 未变化的生产对象 |

## 磁盘边界

项目只保留最终产物、必要的本地索引及显式要求的导出。AST、HIR、MIR 和后端 IR 默认随任务释放。`--emit` 显式请求的调试输出由用户管理。无须把同一依赖的中间文件复制到每个项目或每种优化模式。

共享缓存位于 `~/.zeno/cache`。键包括编译器与工具链身份、格式版本、目标及特性、构建模式、ABI、单元指纹、相关清单和锁文件投影、信任配置与按稳定身份排序的实际依赖摘要。不得仅凭时间戳或路径复用。对局部检查只取用相关的依赖解析结果，不将整个工作区的源码摘要作为每个函数的输入。

- 默认上限 **2 GiB**，默认 **14 天**未使用可淘汰。优先删除过期和近期未使用的对象，压缩收益明确的摘要和调试数据。超额无法腾出空间时跳过写入，缓存故障不得改变语义。预算计入索引、对象和临时写入，使用中的对象受保护。
- 相同内容共享一次，原子发布，读取时校验版本、键与内容完整性。损坏项按未命中处理并可重建。不得重放不同目标、授权或诊断源快照的结果。
- `zeno cache stats` 按类别报告实际占用、命中和淘汰，`zeno cache prune` 回收未使用对象。`zeno clean` 默认只清当前项目的构建产物。`--timings`、`--explain-rebuild` 和 `--explain-size` 分别报告阶段耗时、失效边和空间归属。

## 语义查询与补丁预检的快照边界

`zeno context` 与 `zeno preview` 使用与正常检查相同的名称解析、类型、契约、效果和公开摘要逻辑，但只读消费冻结输入，不改变生产语言语义、LLVM 发射或运行时 ABI：

- **统一快照**：`snapshotId` 由包名、目标三元组、编译器版本和按稳定模块路径排序的 `(package, modulePath, sourceHash)` 等语义输入做 256 位摘要；不包含工作区绝对路径、临时目录、时钟或遍历次序。同一规范化输入在冷/热缓存和不同工作区路径下返回相同 JSON 字节。
- **草稿与隔离覆盖层**：`ResolveRequest.overlays` 在源码加载器读取层替换未保存缓冲区或多文件编辑内容并跳过摘要缓存命中；覆盖层不写磁盘。`context` 关闭摘要缓存并省略缓存目录，`preview` 的基线与候选各自在独立内存解析结果上检查，不发布 `Zeno.api`、模块摘要或已验证函数缓存。
- **证据分层**：查询结果区分编译器已证明（`expected`/`actual`/`available`/`facts`/效果与来源）、示例实测（仅 `preview --run-affected` 或正常测试执行后）和未知（`unknowns`/`expectedReason`）。分支事实遵循与正常检查一致的分支合并、早退、移动、`mut` 失效和变量遮蔽规则；源码含错时保留诊断并将无法可靠计算的差异标为未知。
- **候选预检与临时测试**：`preview` 先验证基线快照标识、编辑区间与 UTF-8 边界，再一次性应用全部编辑得到候选；候选不在工作区落盘。`--run-affected` 将基线包树复制到 `out/preview-tmp/<candidateSnapshotId>/pkg` 后覆盖候选文件，使用独立 `--cache-dir` 运行受影响示例，运行结束后删除临时目录；不影响原工程的正式缓存、公开摘要和二进制。
- **影响与测试传播**：公开契约差异来自基线/候选 `PublicApiSummary` 的规范化条目比较；受影响调用方沿候选 HIR 调用图反向闭包计算并稳定去重，只承诺当前快照可见调用方。测试建议来自同文件/模块示例与调用边；缺少依赖边时扩大到包内示例并明确写为未知原因。私有实现变更即使公开摘要不变，也会把变更模块的函数作为行为传播种子以选中相关示例。

## 诊断协议

`--diagnostic-format json` 使用 JSON Lines，每行一个对象。诊断按包、文件、偏移和错误码稳定排序，辅助位置也按源顺序排序。缓存命中与冷检查具有同样的可定位信息。偏移是从零开始的 UTF-8 字节半开区间，行和字节列从一开始。无位置的配置错误指向清单并用零位置。

```json
{"schemaVersion":1,"severity":"error","code":"E0401","message":"use of moved value","stage":"sema","category":"ownership","primarySpan":{"file":"src/main.zn","startByte":118,"endByte":122,"startLine":12,"startColumn":9,"endLine":12,"endColumn":13},"labels":[{"span":{"file":"src/main.zn","startByte":72,"endByte":76,"startLine":10,"startColumn":18,"endLine":10,"endColumn":22},"message":"value moved here"}],"notes":[],"help":["clone explicitly if a second owner is required"],"isStaged":false}
```

| 错误码 | 依次表示 |
| --- | --- |
| E0001–E0004 | 非法符号、未闭合、缺少符号、语法不允许 |
| E0102、E0103 | 模块或包根无法解析、依赖图非法 |
| E0201–E0203 | 未定义、不可见、重复声明 |
| E0301、E0304 | 类型不匹配、有损转换 |
| E0305–E0309 | 违反 NoAlloc、NoPanic、Pure、NoBlock、行为契约 |
| E0310–E0313 | 注解非法、未完成表达式、公开摘要与 `Zeno.api` 不符、效果超出接口或约束的上界 |
| E0401–E0406 | 移动后使用、缺少移动、重复初始化、未初始化、聚合未完成、非法销毁 |
| E0501–E0507 | 访问冲突、局部视图或借用逃逸、视图进入可逸出位置、缺少可写访问、返回来源超出声明或默认来源、`from` 非法、async 跨挂起点持有局部视图或不可挂起守卫 |
| E0601、E0602 | 约束不成立、方法不能动态派发 |
| E0701–E0704 | 缺少信任边界、缺少授权、外部 ABI 非法、布局非法 |
| E0801–E0803 | 静态初值非法、编译期求值失败、确定的非法常量操作 |
| E0901、E0902 | MIR 验证失败、代码生成验证失败 |
| E1001–E1004 | 未知字段或类型错误、配置无效、包身份或锁文件不符、依赖路径无效 |
| E9002–E9003、E9006–E9009 | 远程依赖、栈展开、失败入口函数值、C 包装生成、自动派生调试输出、借用调用约定函数值等 staged 诊断 |

功能暂未支持时 `isStaged` 为真，附 `feature`。缺失实现不能以成功或虚构结果替代。更多工具命令见 [契约与工具](CONTRACTS.md)。

## 已实现的构建驱动

用 `scripts/dev_verify.sh` 或 `scripts/verify_bootstrap.sh` 构建时，编译器旁会安装仅依赖 Python 3 标准库的 `zeno_driver.py`。编译器负责解析、检查、摘要、MIR 与 LLVM IR。辅助脚本负责主机文件指纹和产物校验。缺少脚本、Python 或可用缓存时，编译器仍可独立全量构建。

- `zeno build` 在加载源码和名字解析**之前**先发现构建快照输入（根目录与依赖的 `src/**/*.zn`、内建标准库 `lib/zeno/{core,alloc,std}`、`Zeno.toml`、`Zeno.lock`）并核验构建回执。缓存目录依次取 `--cache-dir`、`ZENO_CACHE_DIR`、`~/.zeno/cache`。按输入集合（含新增/删除文件）、编译器/驱动/`clang`/运行时、目标、构建模式、清单、锁文件、链接参数和相关环境计算指纹。命中且现有输出内容与权限有效时直接跳过 `resolve`/前端/后端并返回；仅产物缺失、内容被改或不可执行时先尝试按已验证的对象与链接记录重链（Dev 二进制）；无法还原才进入增量编译。写入成功后重新校验输入并原子发布记录，失败不发布。
- `--timings` 把各阶段纳秒数写到 stderr：`manifest`、`cache`、`resolve`、`load`、`resolve-names`、`query-probe`、`sema`、`sema-decls`、`sema-bodies`、`sema-consts`、`sema-mono`、`sema-effects`、`sema-contracts`、`sema-api`、`unit-plan`、`query-build`、`unit-materialize`、`query-publish`、`mir`、`llvm`、`toolchain` 与 `cache-publish`。`--explain-rebuild` 报告命中或首次具体重建原因（如 `receipt-missing`、`receipt-corrupt`、`input-changed|<path>`、`input-added|<path>`、`input-removed|<path>`、`manifest-changed|<path>`、`lockfile-changed|<path>`、`output-missing`、`output-modified`、`output-not-executable`、`output-symlink`、`relink-failed`、`compiler-changed`、`toolchain-changed`、`runtime-changed`、`target-changed`、`mode-changed`、`environment-changed`），并输出 `zeno sema functions=<n> checked=<n> reused=<n> instances=<n> materialized=<n>`；检查缓存同时报告 `rechecked`/`reused`/`instances`。二者不改变诊断 JSON。重复构建默认启用校验，`--changed` 与此行为兼容。
- 公开摘要记录参数访问、显式与默认返回来源、泛型（含 `const` 参数类型与默认类型参数）、ABI、导出符号、推导效果与契约、布局/对齐、字段与变体可见性、常量/静态初值、接口超接口、声明性注解及根包公开 `impl` 选择；MIR 与摘要读取同一个 `HirFunction` 函数效果字段。已有项目需审阅 `zeno api --update` 产生的摘要差异。
- 运行 `python3 scripts/test_build_pipeline.py --compiler out/dev/zeno` 检查真实 CLI 的失效与产物校验。函数体复用的适用范围见下文。配额和缓存管理命令仍属于设计目标。

### Dev 后端、HIR 前置可达性与验证

`build` 与 `test` 共用 `session/emit.zn`。测试入口仍用 Hosted、Abort 和原有过滤条件（`SemaOptions.testFilter` 在语义可达性阶段即按过滤条件剪枝未选中示例）。所有函数先通过完整语义检查（类型、借用、所有权、来源 `from`、契约与只读 `Hash`/`Clone` 校验），随后由 `sema/hirReachability.zn` 在单态化前构建 HIR 调用与类型引用图并区分 `codegenLive`（`hir.reachable`）与 `semaLive`（`state.semaReachable`）：
- 按需仅对可达调用与类型执行单态化、成员类型物化、析构/比较特化与 `dropEffects` 清理降级；保留函数指针、闭包、可达 `dyn Interface` 虚表、析构函数、导出符号、失败处理入口、静态初始化器与过滤后的测试入口；无入口库保留全部非内建与根包定义。
- 不可达用户代码中的类型/借用/契约/效果（`@NoAlloc`/`@NoPanic`/`@NoBlock`/`@Pure`/`@Total`、接口 `@May` 上界、根包 `pub` API 摘要）、`Hash`/`Clone` 约束及 `async`/`BridgeC` 延后诊断仍完整保留；MIR 降级（`lowerHirToMir`）仅降级 `hir.reachable` 集合，随后做 CFG/调用验证与 `backend/reachability.zn` 收敛。

当前降级为无捕获闭包生成静态环境。带捕获的环境仍在堆上分配，构造位置计入 `Alloc` 和 `Oom`，项目将内存不足配置为 panic 时也计入 `Panic`。带捕获的非逃逸闭包改用栈环境仍待实现。
动态环境随闭包所有者转移。闭包被销毁时，先按逆序销毁它拥有的捕获值，再释放环境；借用的捕获值和静态环境不随之释放。重新给拥有闭包的局部变量赋值时，先求出新值，再销毁仍留在槽中的旧值。
当前的闭包调用可以重复执行；闭包体不能移出非 Copy 捕获值。消费捕获值需要尚未接通的一次性调用语义。
普通非视图 Copy 值的捕获按值复制。借用非 Copy 值或捕获已有视图的闭包保留来源限制，可在有效期内调用和传给只读回调参数。当前函数类型不编码捕获来源，编译器拒绝把这类闭包作为拥有值返回、存入聚合或传给消费参数。
用带类型的绑定检查 Zeno 函数值的签名，用包装函数改变调用签名。显式转换不能创建或重新解释 Zeno 函数值；具名函数到 `CFunction` 以及直接 C 符号到原始指针仍按 FFI 规则处理。
捕获槽目前只支持读取。直接赋值或通过 `mut` 参数、可变方法修改捕获槽会报 `E0504`；闭包体自己创建的局部变量仍可修改。
具体函数值的签名目前不携带参数访问模式。闭包形参或对具体函数值的间接调用实参使用 `mut`、`move` 时会报 `E0301`，避免把显式的写入或所有权转移当作普通读取。
泛型可调用约束会检查参数的访问方式，包括约束之间的转发。对于非 Copy 参数，只读回调和消费回调不可互换；Copy 值按值传递时，读取和移动等价。
调用泛型回调时，消费形参要求显式移动具名非 Copy 值，拥有型临时值直接交给回调。只读回调借用临时值，由调用方销毁；可变参数的间接调用仍不支持。

Dev 可执行文件在显式 `--jobs 2..32` 或全部非内建模块函数数达到阈值（`>= 128`，默认 8 组）时直接生成多个代码生成单元（`lowerHirSubsetToMir` + `emitLlvmUnitsToFiles`），已彻底移除外部 `llvm-split` 路径与工具依赖；`--jobs 1`、Release、`--emit obj` 和 `--emit llvm-ir` 保持单模块用于确定性校验与双不动点自举。发射阶段仅预计算一次公共类型定义头，按脏单元复用单块 IR 缓冲流式直写 `.unit<u>.ll` 以降低峰值内存，并按各单元实际引用的 HIR 函数集合裁剪 `declare` 外部/跨单元声明。每个声明与泛型实例使用稳定身份（`DefId = PackageIdentity + ModulePath + DeclarationPath`、`InstanceId = DefId + ConcreteGenericArguments + SelectedImplementation`）哈希分配代码生成单元，内部符号（单态实例、drop glue、序列比较、命名闭包环境、static、vtable）同样基于稳定指纹命名，在文件前部新增函数不会引起跨单元大规模失效。链接按单元号 `0..N-1` 排序。

### 对象复用、摘要持久化、反向依赖索引与 `check`/`build` 互通

- **内建编译遥测（`telemetry.zn` / `zeno stats`）**：每次 `check`/`build`/`test` 自动采集完整分阶段耗时（`stages_ns`）与增量计数器（含 `files_parsed`、`modules_resolved`、`declarations_rebuilt`、`functions_checked` 与 `functions_materialized` 分离统计、`instances_created`/`reused`、`queries_loaded`/`validated`、`cache_bytes_read`/`written`、`objects_compiled`/`reused`、`link_time`），并原子持久化到 `<cache>/stats-v1/last.json` 与 `last.txt`；可通过 `--stats`、`--stats-json <path>`、`ZENO_STATS_JSON` 或 `zeno stats --format json|text` 直接读取。
- **文件级解析增量（`resolve/fileSummary.zn`，`<cache>/files-v1/*.fsum`）**：持久化每个模块的 `FileSummary`（含内容哈希、导入列表、声明索引、注释无关的 token 规范化函数体哈希 `bodyHash`、字节区间与已验证依赖摘要）。未变更文件完全跳过词法分析与语法分析（单函数修改仅 `files_parsed = 1`），仅在函数体或非常量字面量需要降级/物化时按需延迟解析。
- **模块级声明与名字解析复用（`resolve/moduleSummary.zn` + `sema/moduleSummarySema.zn`，`<cache>/modules-v1/*.msum`）**：完全基于稳定身份（`DefId`/`ModulePath`/参数化规范类型 `$P<k>`，绝不持久化进程内 Arena 下标）保存类型壳、泛型参数、结构体字段、枚举变体、接口方法、顶层函数、impl 块与可求值常量。上游模块可见面未变时，未变更模块直接从 `ModuleSummary` 恢复名字解析结果与 Sema 声明，无需解析 AST。
- **函数级查询系统与持久化反向依赖索引（`driver/queryEngine.zn` + `driver/depIndex.zn`，`ZENO_QUERY_V4`，`<cache>/checks-v1/<projectKey>.qdb`）**：纯 Zeno 实现（带 256 位完整性校验与快速编译器元数据指纹），覆盖 `parseFile`、`resolveModule`、`resolveSignature`（含 `from` 返回来源）、`checkBody`、`inferEffects`、`instantiate`、`layoutOf`、`lowerMir` 与 `emitCodegenUnit`，并持久化模块快照（`MS`）、声明布局快照（`DL`）、类型嵌套边（`DT`）及反向依赖索引（`RD`：`SignatureReaders`/`BodyReaders`/`EffectReaders`/`LayoutReaders`/`ConstReaders`/`MethodLookupReaders`/`ImplReaders`/`NameLookupReaders`/`InstanceReaders`）。
- **受影响依赖传播与 Tarjan SCC 早停**：增量验证从变更/删除模块出发沿反向索引精确播种并做 O(受影响集合) BFS 传播，无关模块与无关函数（如独立调用链 `D() -> E()`）零验证直接复用；支持注释无关、常量求值同值早停、新增未使用公开函数零无关失效、结构体布局传递展开，以及基于迭代 Tarjan 强连通分量的递归函数组不动点早停。命中后恢复直接效果与调用边，重新运行效果传播、契约与公开摘要；若已复用函数触发效果诊断，按需物化对应函数体以确保诊断位置与冷检查逐字节一致。
- **按单元对象复用（`driver/unitPlan.zn`）**：Dev 多单元 `build` 复用查询缓存中已校验的函数与泛型实例，按统一规范指纹计算每个单元的内容哈希并探测 `objects-v1`。仅对未命中的脏单元按需物化 HIR、按需实例化脏单元所需泛型实例（`instantiateDemandMonosForSeeds`）、执行子集 MIR 降级（`lowerHirSubsetToMir`）、流式发射脏单元 `.ll`（`emitLlvmUnitsToFiles`）并并发调用 `clang -c`；未变更单元直接复用已校验的 `.o` 文件并按序链接。
- 如果仅缺少最终可执行文件（或成品内容被改坏、不可执行、被替换为符号链接），驱动会在 `resolve` 之前校验上次成功构建的快照输入、链接记录和全部对象，匹配后直接重链，重复完全相同输入保持零解析、零后端、零新对象。缓存损坏按未命中处理并自动重建。
