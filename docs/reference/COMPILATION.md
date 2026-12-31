# 编译、增量与缓存

整体结构与代码入口见[编译器架构](COMPILER_ARCHITECTURE.md)。本文展开各请求的复用边界和后端规则。

## 工作模式

| 请求 | 必须完成 | 默认产物 |
| --- | --- | --- |
| `zeno check` | 解析、名字解析、类型和契约检查、访问与必要的控制流验证，比对 `Zeno.api` | 摘要与诊断，无目标代码或链接 |
| `zeno build` | Debug 模式按需生成变更单元、复用不变对象、必要时链接 | `<pkg>/build/debug/` 下的最终产物 |
| `zeno build --release` | 使用 clang `-O3` + ThinLTO（全平台并行多单元 + 链接 `libzeno-runtime.bc`）优化可达代码、跨包内联 `std -> runtime`、检查目标 ABI | `<pkg>/build/release/` 下的最终产物 |
| `zeno test --filter <pattern>` | 按测试名选择用例，独立构建测试入口 | 测试结果，不混入生产对象 |

命令为前端与驱动的接口约定。Debug 优先低延迟生成代码（默认 `-O0` + `libzeno-runtime.a`），保持 `std -> runtime` 清晰隔离与极速增量缓存。`--release` 是预设：选择 Release 布局并使用 LLVM `-O3`，在 macOS/Linux/Windows 统一启用 ThinLTO（`-flto=thin`；Linux/Windows 自动选用 `lld`）与运行时 LLVM Bitcode（`libzeno-runtime.bc`），允许跨包内联以消除 `std -> runtime` 薄 C ABI 包装层；较大的根包可拆为 8、16 或 32 个 ThinLTO 单元，小包或显式 `--jobs 1` 保持单单元。编译配置由编译器拥有的 `CompileConfig` 表示（`BuildProfile::{Debug, Release}`、优化级别 `O0/O1/O2/O3/Os/Oz` 与 LTO `Off/Thin`），CLI 可用 `--debug`/`--release`、`-O*`、`-flto=thin`、`-fno-lto` 独立覆盖预设字段；缓存键包含 profile、优化级别与目标有效 LTO 模式。两种布局共用语义、布局约束、清理与错误行为。没有变化且最终产物有效时，跳过代码生成和链接。只有输出缺失则尽量从已验证对象重新链接。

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

共享缓存位于 `~/.zeno/cache/v1/`（按格式版本分目录，升级时自动清理旧版本残留目录）。键包括编译器与工具链身份、格式版本、目标及特性、构建模式、ABI、单元指纹、相关清单和锁文件投影、信任配置与按稳定身份排序的实际依赖摘要。不得仅凭时间戳或路径复用。对局部检查只取用相关的依赖解析结果，不将整个工作区的源码摘要作为每个函数的输入。

- 默认上限 **2 GiB**，默认 **14 天**未使用可淘汰。自动与手动回收覆盖 `objects/`、`dylib/`、`body-mir/`、`artifact/`、`thinlto-cache/`、`packages/`、`query-data/`、`package-artifacts/`、`dependency-index/` 等全部重型目录，超额无法腾出空间时跳过写入，缓存故障不得改变语义。使用中的对象受 10 分钟保护窗口保护。
- 相同内容共享一次，原子发布，读取时校验版本、键与内容完整性。损坏项按未命中处理并可重建。不得重放不同目标、授权或诊断源快照的结果。
- `zeno cache status` 按类别报告实际占用，`zeno cache prune` 回收未使用对象与旧版本缓存残留。`zeno clean` 默认清理当前项目的 `build/` 产物（支持 `--deps`、`--global`/`--cache`、`--all`）。`--timings`、`--explain-rebuild` 报告阶段耗时与失效边。

## 语义查询与补丁预检的快照边界

`zeno query context` 与 `zeno query preview` 使用与正常检查相同的名称解析、类型、契约、效果和公开摘要逻辑，但只读消费冻结输入，不改变生产语言语义、LLVM 发射或运行时 ABI：

- **统一快照**：`snapshotId` 由包名、目标三元组、编译器版本和按稳定模块路径排序的 `(package, modulePath, sourceHash)` 等语义输入做 256 位摘要；不包含工作区绝对路径、临时目录、时钟或遍历次序。同一规范化输入在冷/热缓存和不同工作区路径下返回相同 JSON 字节。
- **草稿与隔离覆盖层**　`ResolveRequest.overlays` 在源码加载时替换未保存缓冲区或多文件编辑内容，覆盖层不写回源码。有可用查询缓存目录时，`context` 和 `preview` 只读复用有效摘要与未受覆盖影响的上游包产物。覆盖层优先于缓存内容。`preview` 在各自独立的内存解析结果上检查基线与候选。两条命令均不发布 `Zeno.api`、模块摘要或已验证函数缓存。
- **证据分层**：查询结果区分编译器已证明（`expected`/`actual`/`available`/`facts`/效果与来源）、示例实测（仅 `preview --run-affected` 或正常测试执行后）和未知（`unknowns`/`expectedReason`）。分支事实遵循与正常检查一致的分支合并、早退、移动、`mut` 失效和变量遮蔽规则；源码含错时保留诊断并将无法可靠计算的差异标为未知。
- **候选预检与临时测试**：`preview` 先验证基线快照标识、编辑区间与 UTF-8 边界，再一次性应用全部编辑得到候选；候选不在工作区落盘。`--run-affected` 将基线包树复制到 `out/preview-tmp/<candidateSnapshotId>/pkg` 后覆盖候选文件，使用独立 `--cache-dir` 运行受影响示例，运行结束后删除临时目录；不影响原工程的正式缓存、公开摘要和二进制。
- **影响与测试传播**：公开契约差异来自基线/候选 `PublicApiSummary` 的规范化条目比较；受影响调用方沿候选 HIR 调用图反向闭包计算并稳定去重，只承诺当前快照可见调用方。测试建议来自同文件/模块示例与调用边；缺少依赖边时扩大到包内示例并明确写为未知原因。私有实现变更即使公开摘要不变，也会把变更模块的函数作为行为传播种子以选中相关示例。

## 诊断协议

`--json` 使用 JSON Lines，每行一个对象。诊断按包、文件、偏移和错误码稳定排序，辅助位置也按源顺序排序。缓存命中与冷检查具有同样的可定位信息。偏移是从零开始的 UTF-8 字节半开区间，行和字节列从一开始。无位置的配置错误指向清单并用零位置。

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

编译器完全由纯 Zeno 驱动：解析、检查、摘要、MIR、LLVM IR、object 缓存恢复/校验、多单元并发 `clang` 编译和链接都在编译器进程内完成，不依赖 Python 辅助脚本。未启用缓存或缓存不可用时仍可独立全量构建。

- `zeno build` 与 `zeno check` 在加载源码和名字解析**之前**先发现快照输入（根目录与依赖的 `src/**/*.zn`、内建库 `lib/zeno/{core,runtime,alloc,std}`、`Zeno.toml`、`Zeno.lock`；`build`/`test` 额外纳入各包 `res/`，`check` 排除 `res/` 并纳入 `Zeno.api`）并由纯 Zeno 二进制快照存储（`snapshots/*.zsnap`，`ZSN2`）核验内容指纹（绝不凭 1 秒粒度 `mtime` 跳过源码哈希；外部工具链二进制通过 `snapshots/tools.zbin` 按 `(path, size, mtime)` 缓存内容摘要以避免重复读取百兆工具二进制）。**构建域与 CLI 查询域彻底分离**：默认模式下，增量构建产物按包就地落在各自 `<pkg>/build/`（`lib/zeno/{core,runtime,alloc,std}/build/`、`<dep>/build/`、`<root>/build/`，其中 `runtime` 仅生成接口 `PackageArtifact` 与增量索引、不产对象，上游目录只读时自动回退至 `<root>/build/deps/<pkgName>/`），CLI 探测与查询缓存落在全局 `~/.zeno/cache/`（纯 `check`/`api` 绝不在项目或标准库下创建 `build/`）；显式指定 `--cache-dir <dir>` 或 `ZENO_CACHE_DIR` 时，两域严格隔离在 `<dir>/build/` 与 `<dir>/query/` 下。`build` 命中且现有输出有效时直接跳过 `resolve`/前端/后端并返回；仅产物缺失或被改时由纯 Zeno 直接读取 `<buildRoot>/links/<req>.zlnk`（`ZLN3`，每条对象绑定所属 `<pkg>/build/` 路径）与对应 `<pkg>/build/objects/<h2>/<key>.zobj`（`ZOB2`）调用 `clang` 重链；`check` 命中且对应 `.qidx` 完整时直接返回 `cache_hit_kind="check-hit"`（`files_parsed=0`、`cache_bytes_written=0`）。写入成功后重新校验输入并原子发布记录，失败不发布。
- `--timings` 把各阶段纳秒数写到 stderr：`manifest`、`cache`、`resolve`、`load`、`resolve-names`、`query-probe`、`sema`、`sema-decls`、`sema-bodies`、`sema-consts`、`sema-mono`、`sema-effects`、`sema-contracts`、`sema-api`、`unit-plan`、`query-build`、`unit-materialize`、`query-publish`、`mir`、`llvm`、`toolchain` 与 `cache-publish`。`--explain-rebuild` 报告命中或首次具体重建原因（如 `receipt-missing`、`receipt-corrupt`、`input-changed|<path>`、`input-added|<path>`、`input-removed|<path>`、`manifest-changed|<path>`、`lockfile-changed|<path>`、`output-missing`、`output-modified`、`output-not-executable`、`output-symlink`、`relink-failed`、`compiler-changed`、`toolchain-changed`、`runtime-changed`、`target-changed`、`mode-changed`、`environment-changed`），并输出 `zeno sema functions=<n> checked=<n> reused=<n> instances=<n> materialized=<n>`；检查缓存同时报告 `rechecked`/`reused`/`instances`。二者不改变诊断 JSON。重复构建与检查默认启用快照校验。
- 公开摘要记录参数访问、显式与默认返回来源、泛型（含 `const` 参数类型与默认类型参数）、ABI、导出符号、推导效果与契约、布局/对齐、字段与变体可见性、常量/静态初值、接口超接口、声明性注解及根包公开 `impl` 选择；MIR 与摘要读取同一个 `HirFunction` 函数效果字段。已有项目需审阅 `zeno api --update` 产生的摘要差异。
- 运行 `python3 scripts/test_build_pipeline.py --compiler out/debug/zeno` 检查真实 CLI 的失效、分片局部损坏隔离、跨工程包摘要复用与产物校验。缓存管理支持 `zeno cache status` 与 `zeno cache prune [--max-mb <N>]`（同时自动清理旧版 `build/dev/` 残留目录），且构建后按 5 分钟节流自动对重型缓存目录执行默认 2 GB 软上限与 14 天 TTL 淘汰（含 10 分钟保护窗口，可通过 `ZENO_CACHE_MAX_MB` 覆盖）。

### Debug 后端、HIR 前置可达性与验证

根包 Debug 构建中，若至少 16 个单元全部待编译且无 0 号单元历史耗时，优先提交负责入口、静态数据和虚表的 0 号单元；这只改变任务提交顺序，链接与 IR 清单仍按单元编号排列。缓存格式和失效规则不变。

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

Debug 根包直接生成逻辑代码生成单元（CGU），不依赖 `llvm-split`。显式 `--jobs 1` 或请求单模块 `--emit obj` / `--emit llvm-ir` 时不走多单元发射。常规并行可执行构建可以分别编译上游包和根包，再按上游包拓扑序与根包单元号链接。发射器预计算类型定义，按脏单元的实际引用生成所需类型头与跨单元声明。声明和泛型实例依据稳定身份（`DefId`、`InstanceId`）分组；调度顺序不参与单元身份。具体分组规则见下文。

### 包级独立编译（`PackageArtifact`）、双域分离磁盘缓存与 `check`/`build` 互通

文件和模块摘要从磁盘分片解码时，源码位置已统一为占位文件编号 0。载入缓存直接接收解码结果，不再复制所有声明、导入和泛型元数据；挂接到当前模块时仍重绑定实际文件编号。因此只改变会话内的数据所有权，不改变分片格式、失效判断或诊断位置。

可搬迁安装目录与无需源码的模板消费契约见[可发布编译包目标设计](COMPILED_PACKAGES.md)。

磁盘缓存与产物按作用域拆分为**项目内模块本地构建域（`<pkg>/build/`）**与**跨工程全局版本化缓存域（`~/.zeno/cache/v1/`）**（显式 `--cache-dir <dir>` / `ZENO_CACHE_DIR` 隔离为 `<dir>/build/` 与 `<dir>/query/`；所有数据块均采用不可变内容寻址 + 48 字节自认证二进制帧 + 单次原子索引发布；任意单块损坏均局部隔离重建，不破坏其余干净分片）：

```text
# 域 A：项目内模块本地构建与输出（统一收口在各自 <pkg>/build/）
<dep>/build/                       # 项目内本地路径依赖包独立编译产物与连续增量缓存
 ├── artifact/                     # 拆分格式 v3：idx/*.zpi + var/*.zpv + blk/<h2>/*.{zpa,zpt}
 ├── objects/                      # 256 路扇出单元对象块（ZOB2）
 ├── dylib/                        # 本地依赖包 Debug 动态库缓存
 ├── body-mir/                     # 位置无关 BodyMir 分片
 ├── file-index/                   # 包内分片二进制 FileSummary（ZFI2 + ZFS2）
 ├── module-summaries/             # 包内分片二进制 ModuleSummary（ZMI2 + ZMS2）
 ├── query-index/                  # 包内轻量根查询索引（ZQI2）
 ├── query-data/                   # 包内热冷分离分片查询数据（Hot ZQH2 + Cold ZQC2）
 └── dependency-index/             # 包内分桶持久化反向依赖索引（ZDD2/ZDB2/ZDW2）
<root>/build/                      # 当前根模块统一构建输出与缓存
 ├── debug/<app>                   # 默认 Debug 最终产物
 ├── release/<app>                 # 默认 Release 最终产物
 ├── out/<triple>/                   # `zeno package` 发布输出（库 `<name>-<version>.zpkg`；应用 `<profile>/<name>[.exe]` + 可选 `<name>.zres`）
 ├── res/                          # 静态资源封装缓存（stat 指纹、原始 `.zres` 与最小 `.rodata` `res.o`）
 ├── test/<pkg>.harness            # 测试 harness 可执行文件与 .tests 清单
 ├── benchmark/                    # 基准 harness 可执行文件
 ├── snapshots/                    # build 快照（b_*.zsnap，ZSN2）与工具内容摘要（tools.zbin）
 ├── objects/                      # 256 路扇出根包单元对象块（ZOB2）
 ├── dylib/                        # 根包或隔离模式的 Debug 动态库
 ├── body-mir/                     # 根包 BodyMir 缓存
 ├── thinlto-cache/                # 仅在显式 `--cache-dir` / `ZENO_CACHE_DIR` 隔离模式下使用（默认共享全局 `~/.zeno/cache/v1/thinlto-cache/`）
 ├── links/                        # 跨包多对象库链接计划（ZLN3）与链接输入跳过回执（ZLO1）
 ├── deps/                         # 仅本地路径依赖目录只读或 --cache-dir 隔离时使用的回退区
 ├── preview-tmp/                  # preview --run-affected 隔离临时工作区（运行后清理）
 └── stats/                        # build 编译遥测（build-last.json / build-last.txt）

# 域 B：跨工程全局版本化缓存（默认 ~/.zeno/cache/v1/；纯 check 绝不污染项目树）
~/.zeno/cache/v1/
 ├── packages/{core,runtime,alloc,std,<git-dep>}/  # 跨工程共享编译缓存（不污染 lib/zeno/*/build/）
 ├── dylib/                        # 跨工程共享 Debug 运行时与标准库/SDK 动态库
 ├── thinlto-cache/                # 跨工程共享 Release ThinLTO 链接期增量缓存（`cli` / `llvm-worker` / `zeno-core` 跨应用复用 LLVM 优化对象）
 ├── git/                          # 离线 Git 依赖内容寻址缓存
 ├── snapshots/                    # check 快照（c_*.zsnap，ZSN2）与 tools.zbin
 ├── package-artifacts/<pkg>/      # 纯 check/api 语义级 PackageArtifact（ZPKA v3 + ZPKT v1）
 ├── module-summaries/             # 根包分片二进制 ModuleSummary（ZMI2 + ZMS2）
 ├── file-index/                   # 根包分片二进制 FileSummary（ZFI2 + ZFS2）
 ├── query-index/                  # 轻量根查询索引（ZQI2）
 ├── query-data/                   # 热冷分离分片查询数据（Hot ZQH2 + Cold ZQC2 懒加载）
 ├── dependency-index/             # 按键哈希分桶的持久化反向依赖索引（ZDD2/ZDB2/ZDW2）
 └── stats/                        # CLI 查询遥测（query-last.json / query-last.txt）
```

- **包级独立编译、包内连续增量与多单元对象复用（`packageArtifactTypes.zn` + `cache/packageArtifact.zn` + `driver/packageBuild.zn`）**：
  - 按严格无环包拓扑序自底向上独立编译闭合上游包（`core` → `runtime` → `alloc`/`std` → 本地/三方依赖包 → 根应用）。每个包产出二进制 `PackageArtifact`（与人工审阅的 `Zeno.api` 独立维护）；其中 `runtime` 是预编译接口包，从 runtime 接口 HIR 固化公开声明与效果上界但不产 `.zobj`，`std` 通过常规 `use runtime.*` 调用，后端从 runtime 接口 HIR 生成 LLVM `declare`，安装版只从所选 SDK 的 `targets/<triple>/runtime/` 定位运行时；非安装版可通过 `ZENO_RUNTIME_DIR` 指定目录，Debug 严格链接 `libzeno-runtime.a`，全平台 Release ThinLTO 严格链接 `libzeno-runtime.bc` 以实现跨包内联（不做静默回退）。输入项目位于包含 `lib/zeno` 的源码工作区时优先使用该工作区的标准库源码并从源码编译标准包，不复用 SDK 的 `sources/stdlib` 或已安装包；自举 Stage 0 脱离 SDK 目录运行种子编译器，确保旧种子的标准库接口不会遮蔽当前源码。`PackageArtifact` 包含 8 个逻辑分节：`PublicInterface`、`TypeMetadata`（无 Arena 下标 `ModuleSummary`）、`LayoutMetadata`（目标固定尺寸/对齐/布局摘要）、`EffectSummary`（已验证函数推导效果与预编译实例）、`GenericTemplates`（按需泛型/常量模板索引）、`ImplIndex`（含析构与虚表符号）、`ObjectManifest`（全部单元 `.zobj` 键与定义符号清单）与 `DependencyFingerprint`（直接上游 `interfaceFingerprint`）。
  - **包内连续多编辑增量、最小库构建与全模式多单元 `.zobj` 拆分**：每个上游包在其自身缓存目录（`<pkg>/build/` 或回退/查询包目录）内持久化独立的 `file-index/`、`module-summaries/`、`query-index/`、`query-data/` 与 `dependency-index/`，每次修改都在上次分片的基础上按脏分片增量更新（`zeno check`、`zeno build` 与 `zeno test` 均直接复用预编译上游 `PackageArtifact` / `.zpkg`）。上游库构建采用最小可达集合（`codegenLive` 仅保留对外公开导出、`@Export`、析构函数、具体 trait impl、测试/基准 harness 钩子与泛型模板引用的具体辅助函数；死私有函数仍保留在 `semaLive` 完成完整效果/所有权检查，不膨胀 MIR/LLVM/对象）。无论 Debug 还是 Release（只要未指定 `--jobs 1`），较大上游包均按确定性、与 `--jobs` 无关的规模阈值自动拆分多 CGU（Debug `>= 128` 函数拆 `8/16/32/64/128` 单元；Release `>= 256` 函数拆 `8/16/32` ThinLTO 单元，消除单模块 LTO 串行尾延迟），并通过 `planCodegenUnits` + `materializeDirtyUnits` + `compilePackageUnitsToObjectCache` 仅对脏单元按需物化并并行编译 `.zobj`，其余干净单元直接复用。
  - 下游包消费上游普通跨包调用时直接注入接口、布局与闭包包效果不动点，跳过上游源码读取、词法/语法分析与函数体检查；泛型实例化、非常量字面值求值与跨包内联按需解析对应模板文件。独立包产物中的非泛型函数/static/vtable 以 `hidden` 发射，单态化泛型实例/泛型 shim/闭包与异步 `.ctor` 以 `weak_odr hidden` 发射，确保兄弟包各自实例化同一泛型时链接期无重复符号冲突。
  - 每个包的 `checkKey` 仅依赖自身源码与直接上游的 `interfaceFingerprint`（排除上游私有非泛型函数体与对象键）。当上游依赖包仅修改私有实现且对外接口/布局/效果/泛型模板稳定时，仅增量重编该包受影响单元 `.zobj`，下游依赖包直接命中 `PackageArtifact`，根应用 `functions_checked = 0` 且 `objects_compiled = 0`，直接重链生成新二进制。
- **内建编译遥测（`telemetry.zn` / `zeno cache stats`）**：每次 `check`/`build`/`test` 自动采集完整分阶段耗时（`stages_ns`，含 `package_compile`）与增量计数器（含 `files_parsed`、`modules_resolved`、`declarations_rebuilt`、`functions_checked` 与 `functions_materialized` 分离统计、`instances_created`/`reused`、`queries_loaded`/`validated`、`cache_bytes_read`/`written`、`cache_shards_read`/`written`、`cache_chunks_reused`、`package_summaries_reused`、`packages_compiled`/`reused`、`package_files_parsed`、`package_functions_checked`/`reused`、`package_objects_compiled`/`reused`、`objects_compiled`/`reused`、`link_time`），并按域原子持久化到 `<buildRoot>/stats/build-last.{json,txt}` 与 `<queryRoot>/stats/query-last.{json,txt}`；可通过 `--timings`、`ZENO_STATS_JSON` 或 `zeno cache stats [path] [--scope all|build|query] [--json]` 直接读取。
- **文件级解析增量（`resolve/fileSummary.zn`）**：上游闭合包（`core`/`runtime`/`alloc`/`std` 与本地依赖包）统一经 `PackageArtifact` 复用（原过渡目录 `package-summaries/` 已移除）；根包模块按约 16–24 模块/片存入 `<queryRoot>/file-index/`，仅写入脏分片，未变更文件完全跳过词法分析与语法分析（单函数修改仅 `files_parsed = 1`）。
- **模块级声明与名字解析复用（`resolve/moduleSummary.zn` + `sema/moduleSummarySema.zn`）**：完全基于稳定身份（`DefId`/`ModulePath`/参数化规范类型 `$P<k>`，绝不持久化进程内 Arena 下标）分片二进制持久化至 `<queryRoot>/module-summaries/`，仅更新脏分片并跳过已由上游 `PackageArtifact` 承载的模块。上游模块可见面未变时，未变更模块直接恢复名字解析结果与 Sema 声明，无需解析 AST。
- **热冷分离分片查询系统与分桶反向依赖索引（`driver/queryEngine.zn` + `driver/queryStore.zn` + `driver/depStore.zn`）**：纯 Zeno 二进制实现（`ZQI2`/`ZQH2`/`ZQC2` + `ZDD2`/`ZDB2`/`ZDW2`），去除环境指纹中的 `cwd` 以支持跨工作树复用。冷查询数据（重型依赖表与泛型重放规格）仅对受影响候选或脏代码生成单元按需懒加载；热行预存 `unitFp` 与 `isConcrete` 供 `unitPlan.zn` 零冷读取直算单元指纹；发布时仅编码并写出脏分片，且对反向依赖索引按 `(ShardId, LocalSlot)` 稳定读端引用做 O(脏分片) 增量 delta 补丁，无变更时实现 0 字节写入早退。
- **受影响依赖传播与 Tarjan SCC 早停**：增量验证从变更/删除模块出发沿分桶反向索引按需加载对应桶并做 O(受影响集合) BFS 传播，无关模块与无关函数零验证直接复用；支持注释无关、常量求值同值早停、新增未使用公开函数零无关失效、结构体布局传递展开，以及基于迭代 Tarjan 强连通分量的递归函数组不动点早停。
- **逻辑代码生成单元解耦、模块优先稳定分组与单元极简 LLVM IR（`backend/codegenUnits.zn` + `llvm/runtimeAbi.zn` + `backend/layoutAbi.zn` + `driver/unitPlan.zn`）**：
  - **逻辑 CGU 数量与并发数**：`--jobs` 控制进程内构建调度器的工作线程数（默认 8、上限 32）。Debug 根包 `<128` 个自有函数时，显式并行度可决定单元数；从 128 个函数起通常按规模选择 16、32、64、128 或 256 个单元（首档显式并行度超过 16 时取该并行度）。例如，2,000 个自有函数的根包在 `--jobs 4` 和 `--jobs 8` 下都是 64 个单元。上游包和 Release ThinLTO 使用各自的分组规则。
  - **模块优先五层稳定分组**：小模块（`<= 16` 函数）与普通模块（`17..64` 函数）按 `<pkg>::<modulePath>` 稳定哈希保持模块内聚（编辑普通模块不再跨全工程懒解析无关文件）；大型模块（`> 64` 函数）内部拆分为 `ceil(N / 48)` 个稳定子单元以收敛大文件修改影响半径；泛型实例按稳定 `InstanceId` 分组；纯 `core`/`runtime`/`alloc`/`std` 项隔离在专属末尾单元（4..15 单元保留 1 个，16..63 保留 2 个，>=64 保留 4 个），修改业务代码绝不重编标准库 `.o`。
  - **单元级按需 LLVM IR 声明（`UnitDependencies`）**：多单元与独立包发射按单元维护实际依赖集合（`ReferencedFunctions`、`ReferencedTypes`、`ReferencedStatics`、`ReferencedVtables`、`RequiredDropGlue`、`RequiredRuntimeSymbols` 与内建辅助函数），预分桶 `unitMirFunctions` 与类型定义缓存，仅输出本单元实际引用的类型定义（传递闭包）、跨单元函数声明、静态变量外部声明、虚表外部声明、运行时符号声明与 `@.zeno.*` 内部辅助函数，将每单元扫描复杂度从 O(N_hir) 降至 O(|UnitDeps|)，单模块 `--emit llvm-ir` 路径保持不变以确保自举双不动点确定性。
- **按单元对象复用与链接输入零变化跳过（`backend/link.zn` + `cache/snapshotStore.zn`）**：`probeUnitCacheKeys` 纯 Zeno 直探 `<buildRoot>/objects/<h2>/<key>.zobj`，仅对未命中的脏单元按需物化 HIR、按需实例化脏单元所需泛型实例、执行子集 MIR 降级；若全部对象均命中缓存且有序对象清单、链接参数、运行时与工具链摘要以及现有目标产物内容校验与 `links/out_<hash>.zout`（`ZLO1`）完全一致，则直接跳过对象恢复与最终 `clang` 链接（`objects=0 links=0`），否则由 `std.task.Executor`/`offload` 固定 worker 池并发恢复/编译并链接，成功后原子发布 `ZLN3` 链接计划与 `ZLO1` 输出回执。
- **冷/增量编译核心路径性能与代码膨胀优化（P7）**：
  - **代次单态化映射表（`sema/state.zn::MonoScratch` + `sema/cloneHir.zn`）**：在 `SemaState` 中复用单份代次表（`generation` + `exprSlots`/`bodySlots`/`patternSlots`），每次单态化实例递增 `generation` 实现摊销 O(1) 失效，消除按全局 HIR Arena 下标重复分配与清零大数组的开销。
  - **消除重复 MIR 降级（`mir.zn::MirPrelowerCache` + `sema/dropEffects.zn` + `lowerMir.zn`）**：`check` 模式在清理效果分析后立即丢弃临时 MIR；`build` / `test` 模式保留按 `HirFnId` + `HirBodyId` + `PanicStrategy` 校验的预降级 `MirFunction`，在效果不动点收敛后经 `lowerHirToMirWithCache`/`lowerHirSubsetToMirWithCache` 直接迁入 `MirModule` 并同步最终 `effects`/`trustLevel`，避免同一编译内二次 MIR 降级与峰值内存叠加。
  - **批量 BitSet Drop 数据流与析构摘要缓存（`lowerMir/dropFlow.zn::DropFlowAnalysis` + `sema/dropEffects.zn::DropTypeSummaryCache`）**：将逐 `.Drop` 重复遍历 CFG 改造为单函数一次可达性 + 每块 `GEN`/`KILL` 64 位多字 BitSet 工作表不动点（严格保留常量 Bool `SwitchInt` 裁剪及 `.Drop` 正常边清零/cleanup 边保留语义）；析构函数按 `HirTypeId` 建 O(1) 索引并记忆化类型清理效果摘要。
  - **泛型代码膨胀治理（`llvm/genericShare.zn` + `llvm/terminators.zn`）**：`alloc.vec.Vec<T, A>.{len, isEmpty, capacity, view, viewMut}` 在直接调用点直降为字段 GEP/加载指令，未取函数指针时跳过定义发射；基于内部 `GenericCodegenKey`（覆盖模板标识、所需布局/对齐、调用约定 ABI、析构行为、分配器/实现选择及按需结构填充布局）将可证明行为完全等价的泛型单态化实例与标准库原语 shim 共享为规范符号 `zeno.gshare.<hash>`（单模块 `internal` 唯一发射，多单元与独立包模式 `weak_odr hidden` 防重且支持跨包复用），语义检查、契约、效果推导与独立 `InstanceId` 保持不变。
- **进程级统一构建调度器与全流水线并行（P8）**：
  - **进程内统一调度器（`scheduler.zn::BuildScheduler`）**：单次 CLI 或常驻会话共享全局 `std.task.Executor` 线程池（默认按 `std.os.availableParallelism()` 或 `--jobs` 控并发），配合 `std.sync.AsyncSemaphore` 有界后台包许可与 `std.sync.Channel<T>` 有界生产者-消费者队列，各阶段不再重复创建独立线程池。
  - **LLVM IR 发射与 Clang 编译重叠（P8.1，`backend/emitPipeline.zn` + `session/emit.zn`）**：脏代码生成单元不再等全量 `.ll` 发射完毕再启动 `clang`，改为生产者协程按单元流式写出 `.unit<u>.ll` 后立即推入有界队列，工作线程池中的 `clang` 消费者即刻并发编译并在单单元编译完成后立即删除临时 `.ll`，降低峰值磁盘与内存；`--emit llvm-ir` 与 `--jobs 1` 保持单模块顺序路径以保障自举双不动点校验。
  - **按工作量估算与历史耗时调度 CGU（P8.2，`backend/cguCost.zn` + `emitLlvm.zn`）**：基于各脏单元的 MIR 指令数、基本块数、聚合操作、Drop 清理边与泛型实例密度估算编译工作量，并结合 `<buildRoot>/stats/cgu-costs.txt` 中上次实测的单元编译微秒数降序排程，优先启动最重单元以消除长尾；CGU 稳定身份与最终链接序（`unit0.o..unitN-1.o`）完全保持不变。
  - **包级流水线并行（P8.3，`driver/packageBuild.zn`）**：上游依赖包按拓扑分层（`computePackageLevels`），同层无依赖的兄弟包在共享调度器上并行构建；每个上游包拆分为 `InterfaceReady`（前端解析、语义检查、布局/效果元数据与对象键就绪后立即解锁下游包）与 `ObjectReady`（后台并行执行 MIR/LLVM/Clang 对象编译、查询索引提交与 `PackageArtifact` 落盘，与下游包及根包前端编译重叠，仅在最终链接前统一汇合，并通过 `zeno timing package-objects-wait` 报告汇合等待时间）。
  - **函数级并行语义检查（P8.4，`sema/parallelCheck.zn` + `hir.zn` + `sema/state.zn` + `alloc/src/shared.zn`）**：当待检函数数达到阈值且 `--jobs > 1` 时，先并行懒解析所需未解析模块并前置降级常量，随后零拷贝冻结 `ResolvedPackage`、`ImmutableHirBase` 与 `ImmutableSemaBase` 到只读 `Shared`（绝不复制完整 `SemaState`、绝不对 HIR Arena 加全局锁）；工作线程通过 `AtomicUsize` 游标按体量降序动态窃取待检函数并在每函数轻量局部增量槽中独立检查，结束后经 `Shared.tryUnwrap` O(1) 零拷贝归还主表并严格按原声明 / `DefId` 顺序重映射合并类型、表达式、体、模式、闭包、单态队列与诊断，确保 `--jobs 1` 与 `--jobs N` 产出位级完全一致的 LLVM IR。
- **MIR 优化、近 SSA LLVM IR 发射与 Release `-O3` ThinLTO（P9）**：
  - **DropFlag 静态化（P9.3，`lowerMir/dropFlow.zn` + `lowerMir/opt.zn`）**：`DropFlowAnalysis` 在同一次批量 BitSet 不动点中同时计算 `mayBeSet`（并集）与 `mustBeSet`（交集）；不可达/已移动（`!mayBeSet`）的 `.Drop` 改写为 `.Goto`，必初始化且无 unwind 边（`mustBeSet && !hasCleanup`）的 `.Drop` 去标志化为无条件析构，最后压缩移除全部死 `MirDropFlag` 及其 `SetDropFlag` 语句（编译器自身 drop 栈槽减少 ~98%）。
  - **MIR CFG 简化与清理（P9.2，`lowerMir/opt.zn`）**：折叠常量/退化 `SwitchInt`、剥离 `Nop`/`StorageLive`/`StorageDead`、折叠空 `Goto` 跳转链、执行确定性逆后序（RPO）可达块压缩（保证 `entryBlock == 0` 且支配者严格先于被支配块）、合并单一前驱/后继线性块、传播单定义标量常量临时变量并消除无副作用死临时赋值。
  - **大型聚合值直接就地构造与块拷贝（P9.4，`lowerMir/opt.zn` + `llvm/{operands,statements,terminators}.zn` + `backend/layoutAbi.zn`）**：支持同块单用临时值转发至最终目标、单用 `Call` 返回值直接重定向目标（直接命中 `sret`）、单字段非 packed 枚举载荷（如 `Ok(BigStruct)`/`Some(BigStruct)`）经 `Downcast + Field(0)` 直写载荷区并仅补写 tag、以及无别名 NRVO 直接合并至 `returnLocal`/`%sret`；超过 32 字节的聚合复制/移动清零统一发射 `llvm.memcpy`/`llvm.memmove` 与 `llvm.memset`，避免 SelectionDAG 将大聚合拆成数千条逐字节 `store` 导致 `-O3` 编译退化。
  - **标量与借用指针直接 SSA 发射（P9.1，`llvm/ssa.zn` + `llvm/{state,functions,operands,statements,terminators}.zn`）**：仅对寄存器宽度的 Copy 标量（`i1..i128`/`float`/`double`/`ptr`/`{ ptr, i64 }`）、零大小 `{}`（Unit）与 `borrowPosition` 指针寄存器启用直接 SSA（大型聚合保留内存语义交由 P9.4 优化），涵盖未取地址参数直用 `%arg<k>`、块内局部标量（含多 `return` 函数 `_0`）、单定义支配标量、菱形汇合 `phi`（追踪 `currentLlvmLabel` 精确匹配内联拆分块后的出口标签）及跳过无引用局部变量的 `alloca`，在不引入额外 `opt` 进程的前提下将全量 LLVM IR 缩减超 50%（同时加速 Debug `-O0` 与 Release `-O3` 运行时性能）。
  - **Release `-O3` + 全平台并行 ThinLTO、链接期 LTO 缓存与多单元自举（`backend/link.zn` + `backend/codegenUnits.zn` + `backend/emitPipeline.zn` + `scripts/verify_bootstrap.sh`）**：Debug 构建保持 `-O0` + `libzeno-runtime.a` 隔离与高命中缓存；Release 构建升级为 `-O3` 并在 macOS/Linux/Windows 统一启用 8–32 单元并行 ThinLTO（`-flto=thin`）：Linux/Windows 固定走 `lld`、macOS 自动探测并优先使用 `ld64.lld`（缺失或 `--linker default` 时回退 Apple `ld`），按 `--jobs`（默认 `all`）显式传递并行线程参数（ELF/Mach-O/MinGW `lld` 传递 `-Wl,--thinlto-jobs=<N|all>` 与 `-Wl,--threads=<N|all>`，MSVC `lld-link` 传递 `-Wl,/opt:lldltojobs=<N|all>` 与 `-Wl,/threads:<N|all>`）、`ZENO_RUNTIME_DIR/libzeno-runtime.bc` 严格校验（缺失直接报错 `E0902`，不静默降级）、`<buildRoot>/thinlto-cache` 链接期 ThinLTO 增量缓存（macOS `-Wl,-cache_path_lto`，`ld64.lld`/Linux/Windows GNU 附带 `-Wl,--thinlto-cache-policy=cache_size_bytes=2g:prune_after=336h:prune_interval=1h`，Windows MSVC 传递 `-Wl,/lldltocache:` 与 `/lldltocachepolicy:`；链接进程固定 `currentDir(tempDir)` 并统一传递稳定相对路径 `obj0.o..objK-1.o`，防止随机临时目录路径破坏 LTO 缓存键）以及可重现链接标志（macOS `-Wl,-reproducible`、Linux `-Wl,--build-id=none`、Windows GNU `-Wl,--no-insert-timestamp`、Windows MSVC `-Wl,/Brepro`）。所有大聚合 shim（`core.mem.{replace,swap}`、`Interior.{new,intoInner}`、`Slice.at`、`AsyncFuture.poll` 与异步 `Return`/`Await`）统一采用 `llvm.memcpy`/`llvm.memmove`/`llvm.memset`，避免 ThinLTO 跨模块内联在 SelectionDAG 中展开巨型 FCA load/store。配合 `--ir-manifest <path>` / `--emit ir-manifest` 在 `CodegenUnitArena` 发射时原地计算各上游包与根包 CGU 的纯 IR 256 位摘要，`verify_bootstrap.sh --release` 以多单元并行 ThinLTO 完成跨代跨并发 IR 清单不动点（可选 `--verify-binary` 校验 `gen2/zeno == gen3/zeno` 最终二进制字节级不动点），告别单模块 LTO 退化。
- **编译器峰值内存与数据结构紧凑化（P10）**：
  - **紧凑 HIR / MIR 指令与附加侧表（P10.1，`hir.zn` + `mir.zn`）**：将 `MirStmt`、`MirTerminator`、`MirPlace`、`MirOperand`、`MirLocal`、`MirDropFlag` 与 `HirExpr`、`HirPattern`、`HirBody`、`HirStmt`、`HirMatchArm`、`HirCapture`、`HirPatternField` 重构为定长 `copy struct`，消除节点内的堆 `String`/`Vec` 字段；指令与表达式的可变附加数据按类别剥离至函数/模块侧表（MIR：`callPayloads`、`aggregatePayloads`、`switchPayloads`、`dropPayloads`、`awaitPayloads`、`panicPayloads`、`operands`、`projections`、`spans`、`strings`；HIR：`exprExtras`、`exprIds`、`bodyStmts`、`patternElems`、`patternFields`、`constPool`、`spans`、`strings`）。
  - **确定性字符串驻留（P10.2，`intern.zn::CompilerInterners`）**：按确定性 UTF-8 slab 表将高频重复文本驻留为 32 位句柄（`String -> InternStrId`、`ModulePath -> ModulePathId`、`QualifiedName -> NameId`、`CanonicalTypeText -> TypeKey`），覆盖符号表作用域、HIR 常量/标识符与预计算规范类型键（`precacheTypeKeys`）；稳定字符串仅在跨进程持久化、诊断、公开 API 摘要与符号输出边界物化。
  - **进程内 32 位紧凑索引与容量边界（P10.3，`index.zn`）**：进程内局部索引统一收窄为 `U32`（`HirExprId`、`HirTypeId`、`HirFnId`、`HirDeclId`、`HirBodyId`、`HirPatternId`、`HirLocalId`、`SymbolId`、`SpanId`、`MirBlockId`、`MirLocalId`、`MirFnId`、`MirDropFlagId`、`MirOperandId`、`HirPayloadId`、`MirPayloadId`、`InternStrId`、`ModulePathId`、`NameId`、`TypeKey`），明确容量上限 `indexMaxCapacity = 4_294_967_280`（`0xFFFF_FFF0`）与高 16 位保留哨兵区间 `0xFFFF_FFF0..=0xFFFF_FFFF`（如 `indexSentinelU32 = 0xFFFF_FFFF`），并经 `allocIndexU32` 在超限时给出确定性超限诊断；`SpanTable` 对相邻/零 Span 去重以压缩每节点 8 字节 `SpanId`。
  - **分阶段 `CompilationArena` 与可复用 Scratch 缓冲（P10.4，`arena.zn` + `session/run.zn` + `sema/finalize.zn` + `llvm/ssa.zn` + `backend/emitPipeline.zn`）**：将编译器内存按生命周期划分为 `SourceArena`、`ParseArena`、`DeclarationArena`、`FunctionArena`、`MonoScratchArena` 与 `CodegenUnitArena` 六个阶段：语义检查函数体后提前释放无需保留模块的 `AstArena`（零容量 `AstArena.empty()`）与源码文本，单态化结束后立即释放 8 字节紧凑代次表 `MonoScratchArena`，脏单元物化后批量释放 `QuerySession` 与全部前端 `SourceArena`/`ParseArena`/符号作用域，MIR 降级后立即释放 `HirModule` 函数体与语句侧表，多单元 LLVM 会话准备就绪后立即释放 HIR 表达式/模式/常量池，每发完一个代码生成单元即释放该单元非异步/非入口 `MirFunction` 函数体；并行检查工作线程复用 `typeBuckets`、MIR 数据流复用 `DropFlowScratch`、SSA 分析复用 `SsaScratch`、多单元 IR 发射复用 `CodegenUnitArena`。
- **四阶段全链路提速架构（默认常开、零开关直出）**：
  - **阶段 1（前端/MIR 底座，`itemTree.zn` + `bodyMir.zn` + `ssaMir.zn` + `zmirWire.zn`）**：`ItemTree` 声明骨架剥离函数体偏移实现函数体改动零声明失效；扁平栈 Sema 减少热路径堆分配；位置无关 `BodyMir`（`ZBM1`）持久化缓存免去脏 CGU 中干净函数的重复降级；原生块参数 SSA MIR（`ssaMir.zn`）与紧凑二进制后端线协议 `ZMirWire`（`ZMW1`）；按过滤条件测试自动启用可达优先检查；支持 PGO 采集与优化构建编译器本体。
  - **阶段 2（纯 Zeno 多路复用常驻控制面与轻链接，`daemon/{frame,protocol,capability,governor,workspace,execCtx,server}.zn` + `backend/link.zn`）**：常驻控制面直接由纯 Zeno `zeno daemon serve` 承载（零 `libLLVM` 依赖），`check`/`build`/`test`/`api`/`query`/`lsp` 始终透明接入；采用 POSIX UDS（`0600`）/ Windows 环回 TCP（32B 随机令牌鉴权）10B 多路复用帧协议、0ms 内核文件排他锁选主、Per-Workspace MVCC 不可变快照与 Single-Flight 去重、原生 `std.fs.FileWatcher` 零轮询监听、3 级优先级通道与 `MemoryGovernor` 真实 RSS 三级水位治理（默认 `1024 MiB`、空闲收缩与 `300s` 自动退出）、实时 `FRAME_STDERR`/`FRAME_STDOUT` 流式回传与客户端 `SIGINT` -> `FRAME_CANCEL` 级联取消；极速链接器自动选择（Linux 优先 `mold`/`wild`/`lld`，Windows ThinLTO 自动 `lld`，支持 `--linker` 与 `ZENO_LINKER`）；Debug 多包构建默认启用包级动态库拆分，为运行时与各上游包分别缓存 `.dylib`/`.so`，单文件修改仅重链根程序（发射时按 `LlvmEmitOptions.debugDylib` 关闭跨库符号的 `hidden` 可见性以兼容 ARM64 Mach-O GOT 重定位；单文件与 `--release` 自动静态链接）。
  - **阶段 3（受监管的隔离 `zeno-llvm-worker` 与并行 `JitWorkerPool`，`packages/llvm-worker/` + `backend/workerPool.zn`）**：`compiler/` 与 `zeno` CLI/常驻主控进程全程保持零 `trust`、零 `libLLVM` 动态依赖；独立隔离执行子进程 `zeno-llvm-worker`（`packages/llvm-worker/` 内经 `trust extern "C"` 直调 `libLLVM-23`）仅在需要代码生成/JIT 时按需懒拉起：`--llvm-worker` 模式通过 `std.os.SharedMemory` 8×2MiB 零拷贝环接收文本 IR 或 `ZMirWire`（`ZMW1`）并多线程并行编译 CGU（直写 `ZOB2` 对象块、崩溃 `SIGKILL` 自动隔离自愈单次重试、空闲 60s 回收与 RSS 平滑轮换）；`--jit-worker` 模式由 `JitWorkerPool` 管理 1..4 个严格单线程 fork 隔离 MCJIT/ORC 子进程并行服务 Debug `zeno test`（零 clang、零系统链接、随主控退出干净回收）；缺失 `zeno-llvm-worker` 或 ThinLTO/Windows 时自动无缝回退 `clang` / 测试二进制。
  - **阶段 4（Debug 多态泛型去重，`polyGeneric.zn` + `llvm/genericShare.zn` + `llvm/functions.zn`）**：在前端完整保留类型、借用、来源、效果与契约语义的前提下，Debug 始终启用两层确定性泛型代码共享（`--release` 自动全单态化用户泛型以最大化内联优化）：Layer 1 基于 HIR+Layout 跨包共享 `Vec`/`Box`/`Option`/`Result`/`Shared`/`Mutex`/`Slice`/`raw`/`mem`（`zeno.gshare.<h>`）；Layer 2 对所有用户与标准库泛型按严格语义等价键（含 `TypeDesc` 布局/对齐/填充偏移、有/无符号与浮点原语语义、析构胶水及解析后被调符号）折叠为 `zeno.poly.<h>`——单单元/JIT 模式经 2 轮不动点直接重命名（零 thunk），多单元/分包模式严格按 CGU 局部归桶发射单份 `weak_odr` 函数体与 2 行转发 thunk，确保冷构建与增量构建每个 CGU 的 IR 摘要逐位一致。
- 如果仅缺少最终可执行文件（或成品内容被改坏），驱动在 `resolve` 之前校验快照、链接计划（`links/*.zlnk`）和各包所属 `objects/` 中的全部对象块，匹配后由纯 Zeno 直接调用 `clang` 重链并刷新 `ZLO1` 回执；重复完全相同输入保持零解析、零后端、零新对象。任意分片或单包缓存损坏/删除均局部隔离并自动修复。
