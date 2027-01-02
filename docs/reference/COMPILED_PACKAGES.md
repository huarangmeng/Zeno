# 可发布编译包（`.zpkg`）、调试符号与目标工具链（SDK Layout 3 / `ZPKC` v1）

本文定义 Zeno 预编译库包（`.zpkg`）、应用交付包、跨包 ThinLTO、全链路调试信息（Debug / Release）以及 LSP 跨包语义导航的统一契约。

## 1. 职责边界：Library 保留信息，Application 负责消费与交付

调试体验与最终产物形态由 **Application** 统一决定，**Library 的开发者与使用者都无须选择“是否带调试”或维护多套发布格式**。为同时满足“直接复用上游产物”、“下游零重新编译上游”与“可无缝进入上游源码调试/跳转”三个目标，各层职责严格划分如下：

```text
Library 编译器（唯一完整发布格式）
    │
    ├── 包声明与依赖拓扑（Zeno.toml / deps）
    ├── 类型、语义、效果、布局、泛型模板（artifact/{index, semantic, templates}）
    ├── 完整源码（sources/）
    ├── 原生 Debug 机器码 + 完整 DWARF 调试元数据（objects/native/）
    └── 纯净 Release ThinLTO LLVM Bitcode（objects/bitcode/，不含 !dbg）
            │
            ▼
       library.zpkg（ZPKC v1 单文件随机访问 LZ4 容器）
            │
            ▼
Application 编译器（按编译模式自动消费与交付）
    │
    ├── Debug 模式：零重编复用 objects/native/，输出可调试应用 + Application.dSYM（macOS，临时对象清理前生成）
    └── Release 模式：零重编复用 objects/bitcode/ + libzeno-runtime.bc，走跨包 -O3 ThinLTO，输出精简无调试符号应用
```

核心原则：
- **单一发布格式**：`kind = "library"` 只有一种完整 `.zpkg` 格式，天然覆盖 `check`、`lsp`、`test`、`build --debug`（含完整跨包调试）与 `build --release`（纯跨包 ThinLTO 优化），不再把 `debug` 与 `debug-g` 拆成两套重复对象，也不再允许第三方库在 Debug 下回退到无调试对象。
- **调试随 Application 编译模式决定**：Application Debug 编译自带完整调试能力（支持断点、单步、调用栈与变量查看）；Application Release 编译追求极致性能与最小体积，不携带调试符号。
- **不单设 `ide/` 与 `debug/` 目录**：IDE/LSP 直接复用编译器产出的 `artifact/semantic` + `artifact/templates` 与 `sources/`；Debug 调试元数据直接内嵌于 `objects/native/` 目标文件中。
- **应用交付精简**：`zeno package` 打包 `kind = "application"` 时，仅打包最终原生可执行文件（及可选外置 `<name>.zres` 运行资源），绝不自动携带开发期源码与语义索引；Release 应用不附带调试符号与 `.dSYM`。

---

## 2. 统一 `.zpkg` 容器布局（`ZPKC` v1）

物理存储继续采用单文件 8 字节对齐随机访问容器 **`ZPKC` v1**（`compiler/engine/src/cache/zpkgContainer.zn` + `lz4.zn`）：
- **64 字节固定头**：`"ZPKC"` 魔数、版本 `1`、条目数、目录表偏移/长度，以及覆盖全部载荷与目录表的完整 `Hash256` 校验和（单字节篡改即拒）。
- **按条目自动 LZ4 块压缩**：条目 ≥ 64B 且压缩节省 ≥ 16B 时写入 `codec = 1`（LZ4），否则原样存储 `codec = 0`；目录表保存每条目 `offset`/`storedLen`/`rawLen`/`codec` 与解压明文 `Hash256`。
- **单次打开索引读取（`ZpkgArchiveReader`）**：单包加载全程复用一次 `open()` 与内存目录表。

容器内部统一采用如下扁平精简结构（零 `artifact/blk/<h2>/` 256 路扇出、零 `.irh`、零 `tmp/`、零 `ide/`、零 `debug/`）：

```text
library.zpkg
├── Zeno.toml                          # 净化后的包声明（剥离 workspace/tests/benchmark，重写依赖路径）
├── artifact/
│   ├── index                          # 统一索引（ZPKX v1）：包身份（packageId/sourceId/pkgAbi）、语义索引与代码变体表
│   ├── semantic/<semHash>.zpa         # 语义信息（ZPKA v3）：类型、签名、效果、布局、导出符号与源码位置（跨模式共享）
│   └── templates/<tmplHash>.zpt       # 泛型与常量求值模板（ZPKT v1，零拷贝切片，空则省略）
├── objects/
│   ├── native/<key64>.zobj            # 原生 Debug 对象（ZOB2），统一包含完整 DWARF 调试元数据
│   └── bitcode/<key64>.zobj           # Release ThinLTO LLVM Bitcode（ZOB2），纯净无 !dbg，专注跨包 -O3 优化
├── sources/<relPath>                  # 完整库源码（src/**/*.zn），供源码阅读、LSP 精确跳转与跨包调试
├── deps/<depName>.zpkg/...            # 胖包传递依赖闭包（--thin 瘦包模式写入 CAS 并改写为 cas:<pkgId>.zpkg）
└── res/<relPath>                      # 可选：原始未压缩运行资源（供消费方 App 零重压合并）
```

说明：
- **`artifact/index`（`ZPKX` v1 统一索引）**：将原先分散的 `source.id`、`package.id`、`artifact/idx/*.zpi` 与 `artifact/var/*.zpv` 合并为单文件二进制索引，按 `(checkKey -> semHash/tmplHash/interfaceFp)` 与 `(variantKey -> kind[native|bitcode], releaseMode, compileTag, llvmMajor, objectManifest)` 提供单次 O(1) 读取；`packageId` 对除自身身份字段外的全部条目内容确定性封签。
- **`artifact/semantic/`**：单 profile 第三方库固定只有唯一 1 份 `.zpa`（Check / LSP / Debug / Release 全共享）；多 profile SDK 包（如同时含 `hosted` 与 `freestanding` 的 `core.zpkg`、`alloc.zpkg`）按各自 `semHash` 共存并共享索引。
- **`objects/native/` 与 `objects/bitcode/`**：
  - `objects/native/` 存放 `-O0` PIC 原生目标文件，统一携带完整 DWARF（`FullDebug`），彻底消除原先 `debug` 与 `debug-g` 两套重复对象，并同时服务 Debug 动态库拆分（`libzeno_pkg_*.dylib/.so`）与静态 Debug 链接（`zeno package --debug`）。
  - `objects/bitcode/` 存放 `-O3 -flto=thin`（含多 CGU 8/16/32/64 拆分）纯净 LLVM Bitcode（**不含 `!dbg` 调试元数据**），体积更小、ThinLTO 更快更稳。
- **`sources/`**：打包该库 `src/**/*.zn` 完整生产源码（不含 `tests/`、`benchmark/`、`build/`），经 `ZPKC` v1 LZ4 压缩后体积开销极小，供 IDE 跳转与调试器跨包源码定位。
- **胖包与瘦包（`--thin`）**：默认将传递依赖内嵌在 `deps/<depName>.zpkg/...`（虚拟路径 `<archive>.zpkg!/deps/<depName>.zpkg` 透明解析）；`--thin` 将依赖写入全局内容寻址仓库 `~/.zeno/cache/v1/zpkg/<pkgId>.zpkg`（可由 `ZENO_ZPKG_CAS_DIR` 覆盖），主 `.zpkg` 零 `deps/` 嵌入并在 `Zeno.toml` 写入 `{ path = "cas:<pkgId>.zpkg" }`，天然消除菱形依赖重复。

---

## 3. 上游产物复用、发布态 ABI 与跨包 ThinLTO

### 3.1 解耦的发布态包 ABI（`publishedPackageAbiVersion`）

- **本地可变缓存**（`<pkg>/build/`、`~/.zeno/cache/v1/packages/`）使用精确的 `compilerDigest` 与本地 `clangDigest`，确保编译器源码修改立即失效本地缓存。
- **发布态不可变 `.zpkg`**（SDK 标准包与第三方库）使用显式语义 ABI 版本 `publishedPackageAbiVersion = "zeno-pkg-abi-1"` 计算 `portableCheckKey` 与 `portableVariantKey`：
  - `objects/native/` 绑定 `"native-obj-v1"`（与本机 `clang`/补丁版本解耦）；
  - `objects/bitcode/` 绑定 `"llvm-bc-<major>"`（按 LLVM 主版本校验 ThinLTO Bitcode 兼容性）；
  - 仅在语义序列化、模板、调用约定或布局发生不兼容变更时递增 `publishedPackageAbiVersion`；CLI/LSP/格式化/诊断升级不使 `.zpkg` 生态失效。

### 3.2 零解析、零重编复用与跨包 ThinLTO 保证

当消费工程通过 `kit = { path = "vendor/kit.zpkg" }` 或 SDK 预编标准包依赖 `.zpkg` 时：
1. **Check / Build / Test / LSP 零上游解析与重编**：命中有效 `.zpkg` 时，`package_files_parsed == 0`、`packages_compiled == 0`、`package_objects_compiled == 0`，仅对根包新增的跨包泛型实例化按需从 `artifact/templates/` 实例化。
2. **完整保留跨包 ThinLTO**：
   - Release 构建从上游 `.zpkg` 直接提取 `objects/bitcode/<key64>.zobj` 与 `libzeno-runtime.bc`，连同根包 ThinLTO Bitcode 一并交由 `lld` 执行跨包 `-O3` ThinLTO（含 `-import-instr-limit=30` 与全局共享 `~/.zeno/cache/v1/thinlto-cache`）。
   - 大型库包（`>= 256` 函数）在发布 `.zpkg` 时即按确定性均衡阈值拆分为 8/16/32/64 个 Bitcode CGU，避免单模块 LTO 串行尾延迟，保证消费端缓存复用与从源码冷编译的结果及优化能力一致。
3. **统一无回退对象命中**：由于 `objects/native/` 始终携带完整 DWARF、`objects/bitcode/` 始终为纯净 Release Bitcode，Application 依 Debug / Release 模式直接命中对应上游对象，不再产生“缺 `-dbg` 变体而重编上游”或“静默回退到无调试对象”的问题。

---

## 4. 全链路调试信息架构（Debug 完整可调，Release 零负担）

能否单步断点与查看变量完全由 Application 编译模式决定：**Debug 模式完整可调试，Release 模式专注极致性能与最小体积**。

### 4.1 确定性 DWARF 发射策略（`compiler/engine/src/llvm/debugInfo.zn`）

| 构建模式 | LLVM `DICompileUnit` | 元数据内容 | 运行时开销 | 调试能力 |
| --- | --- | --- | --- | --- |
| **Debug**（库与根应用统一开启） | `emissionKind: FullDebug`, `isOptimized: false` | 完整 Zeno 类型树（`DIBasicType` 整数/浮点/Bool/Char/Unit、`DIDerivedType` 指针与借用、`DICompositeType` Struct 字段名与字节偏移 / Enum / Tuple / Array / Slice / Text）、`DISubroutineType`、形参 `DILocalVariable(arg: 1..N)`、用户局部变量 `DILocalVariable`、词法块 `DILexicalBlock`、精确 `#dbg_declare` 绑定与 `!DILocation` | 零运行时指令开销（`.debug_*` 不映射进运行内存） | 跨包断点、单步、调用栈、**参数与局部变量完整查看** |
| **Release**（库 Bitcode 与默认根应用） | 默认不发射（零 `!dbg`） | 无调试元数据（仅在显式传 `zeno build --release -g` 时为本次编译的根应用单元附加轻量 `LineTablesOnly`） | 零运行时开销、零 Bitcode 膨胀、零 ThinLTO 额外开销 | Release 追求极致优化与最小体积，默认不支持源码断点单步 |

- **Debug `-O0` 变量可见性保证**：在 `FullDebug` 模式下，非共享泛型函数的具名参数（`MirLocalKind.Parameter`）与具名用户局部变量（`MirLocalKind.User`）保留确定性栈槽并绑定 `#dbg_declare`（含间接指针参数与借用参数，跳过编译器匿名临时变量），保证 LLDB 在 `-O0` 下对参数和局部变量执行 `frame variable` / `p <var>` 稳定可读；共享泛型体（`zeno.gshare.*` / `zeno.poly.*`）仅保留行表以保证跨增量构建的逐字节确定性；编译器临时变量继续走直接 SSA。
- **确定性包限定 `DIFile` 路径**：`DIFile` 固定使用 `directory: "."`（绝不泄露 `/Users/...` 或临时构建目录，保持双不动点与跨机逐字节确定性），`filename` 采用包限定逻辑路径（标准库 `lib/zeno/<pkg>/src/...`，第三方库 `<pkgName>/src/...`，根应用/单文件 `src/...` 或 `examples/...`），避免不同包同名文件在调试器中冲突。

### 4.2 链接后调试符号收集与临时对象生命周期

- **macOS（Mach-O OSO Debug Map）**：Mach-O 链接器仅在可执行文件/动态库中写入指向输入 `.o` 的 OSO 路径，若 `TempDir` 在链接返回后立即删除 `obj0.o..objN.o`，所有 DWARF 信息都会丢失。因此全部链接入口（[link.zn](../../compiler/engine/src/backend/link.zn) 的 `runToolchain` / `runToolchainUnits` / `linkCompiledUnitObjects`、[snapshotStore.zn](../../compiler/engine/src/cache/snapshotStore.zn) 的 `relinkFromZln3`、以及 [debugDylib.zn](../../compiler/engine/src/backend/debugDylib.zn) 的 `prepareUpstreamDebugDylibs`）必须遵守严格顺序：
  1. 链接产出目标二进制（可执行文件或 `libzeno_pkg_*.dylib`）；
  2. **在 `TempDir` 销毁之前**，若当前构建需要调试符号（Debug 默认开启，Release 在显式 `-g` 时开启），立即调用 `dsymutil <output> -o <output>.dSYM` 收集全部跨包与根包 DWARF；
  3. 仅在符号收集完成后销毁临时 `.o` 目录；
  4. `ZLO1` 链接跳过快路径同步校验期望的 `<output>.dSYM` 是否存在，缺失时触发重链补齐而非静默跳过；
  5. 独立 Debug 动态库（`libzeno_pkg_<pkg>_*.dylib`）在各自缓存目录伴生 `<dylib>.dSYM`，使默认 Debug 动态库拆分模式同样支持直接进入 `std` 与第三方库单步调试。
- **Linux（ELF）与 Windows（COFF/PE）**：链接器直接将 `.debug_*` / PDB 写入目标产物；`zeno package` 发布 Release 应用时按平台默认剔除内联调试段（如 `-Wl,--strip-debug` / macOS `-Wl,-S` 且不将 `.dSYM` 拷入发布目录，除非显式请求调试符号），确保发布包体积精简。

---

## 5. LSP 与 `.zpkg` 跨包语义导航及同名文件消歧

LSP（[lspEngine.zn](../../compiler/engine/src/cli/lspEngine.zn) + [lspFeatures.zn](../../compiler/engine/src/cli/lspFeatures.zn) + [loader.zn](../../compiler/engine/src/resolve/loader.zn)）直接消费编译器与 `.zpkg` 同一份语义信息，无需额外的 `ide/` 索引目录：

1. **零源码解析消费语义**：加载 `.zpkg` 依赖时直接复用 `artifact/semantic`（`PackageArtifact`）提供补全、悬停、签名提示、工作区符号与跨包引用，跳过上游源码解析。
2. **精确包作用域文件身份（消除同名文件误跳）**：
   - 从 `.zpkg` 注入的每个 `LoadedModule` 携带唯一的虚拟源码规格 `<zpkgSpec>!/sources/<relPath>` 以及所属 `(packageName, sourceId)`。
   - `resolveSpanAbsPath` 严格先按 `m.fileId == fileId` 定位所属模块；对于非根包模块，绝不把相对路径（如 `src/util.zn`）回退拼接到根应用目录 `rootKey` 下，从根本上杜绝 `app/src/util.zn`、`libA/src/util.zn`、`libB/src/util.zn` 同名文件互相误跳。
   - `findModuleIndexForFile` 改为严格匹配规范绝对路径（含物化的 `.zpkg` 源码路径），移除跨包歧义的 `canonFile.endsWith(m.displayPath)` 模糊后缀匹配。
3. **按需只读物化 `.zpkg` 源码**：
   - 当跳转定义、查找引用或工作区符号命中 `.zpkg` 内模块时，LSP 按需从 `.zpkg` 读取 `sources/<relPath>` 并原子写入确定性只读缓存路径 `<queryRoot>/zpkg-sources/<pkgName>-<sourceId16>/<relPath>`（Unix 权限 `0444`，不同包或不同版本天然隔离），返回真实磁盘 URI 供编辑器直接打开与阅读。
   - 当用户在编辑器中打开已物化的 `.zpkg` 源码文件时，LSP 将其映射回对应的只读依赖模块，继续提供悬停与二次跳转；`prepareRename` 明确拒绝重命名 `.zpkg` 与外部只读库中的符号。

---

## 6. 零外部 `clang` 流水线、智能 `lld` 与远程缓存

1. **隔离 Worker Release ThinLTO Bitcode**：`zeno-llvm-worker`（`libLLVM-23`）在 `ZENO_INPROC_RELEASE=1` 或 `ZENO_NO_CLANG=1` 下可直接经 `SharedMemory` 零拷贝运行 `thinlto-pre-link<O3>` 并产出纯净 Bitcode，无需调用外部 `clang`。
2. **直接 `lld` 链接驱动**（`compiler/engine/src/backend/directLink.zn`）：在 `--linker=direct-lld`、`ZENO_LINK_DRIVER=lld`、`ZENO_NO_CLANG=1` 或宿主缺少 `clang` 时，直接调用 `ld64.lld`（macOS `SDKROOT`）或 `ld.lld`（Linux 宿主 CRT / `<sdk>/targets/<triple>/sysroot/` / freestanding `-nostdlib -static`），全程零 `clang` 依赖。
3. **智能 `lld` 发现优先级**（`compiler/engine/src/backend/linkConfig.zn`）：显式 `--linker`/`ZENO_LINKER` → `ZENO_LLD` → 环境变量/`PATH`（若 SDK 声明 `llvm_major` 则校验主版本匹配）→ SDK 内嵌 `<sdk>/libexec/<lld>` → 平台默认回退。
4. **远程内容寻址构建缓存（`ZENO_REMOTE_CACHE`）**：支持 `file://` 与 `https://`（可选 `ZENO_REMOTE_CACHE_TOKEN` 与 `ZENO_REMOTE_CACHE_READONLY=1`），所有拉取块均经本地加密校验后水合落盘。

---

## 7. 第三方库打包（`zeno package`）

第三方库发布能力内置于编译器驱动（[packagePublish.zn](../../compiler/engine/src/driver/packagePublish.zn)）与原生 `zeno` CLI（零 Python 依赖）。在 `kind = "library"` 的包根目录执行零参数命令即可产出**唯一完整形态**的单文件 `.zpkg`（同时内置 `objects/native/` 完整调试原生对象、`objects/bitcode/` Release ThinLTO Bitcode、`artifact/{index, semantic, templates}`、`sources/`、`deps/` 与 `res/`）并完成搬迁自验：

```sh
# 1. 库作者零参数打包（产出唯一完整 .zpkg，无须选择调试或 profile 能力）
zeno package

# 2. 完整用法（支持自定义输出路径与 --thin 瘦包 CAS 去重）
zeno package [path] [--target <triple>] [-o <out>] \
  [--thin] [--force] [--no-verify] [--dry-run] [--jobs <N>] [--json]
```

默认输出路径位于本模块 `<pkgRoot>/build/out/<target-triple>/<name>-<version>.zpkg`（未配置 `version` 时默认 `"0.0.0"`）：
- `-o <dest.zpkg>` 直接输出到指定单文件路径；`-o <dir>` 输出到 `<dir>/<target-triple>/<name>-<version>.zpkg`。
- 消费工程只需在 `[dependencies]` 中写 `kit = { path = "vendor/kit-1.0.0.zpkg" }`，即可零源码解析、零重编支持 `check`、`lsp`、`query search --deps`、`test`、`build --debug`（含完整跨包 LLDB 调试）与 `build --release`（纯跨包 ThinLTO）。
- 依赖图严格拒绝依赖 `kind = "application"` 的包（`E1002`）。

---

## 8. 应用打包与多模块资源体系（`zeno package` + `std.res`）

在 `kind = "application"` 的 `Zeno.toml` 目录执行 `zeno package`（或传 `[path]`）可将主模块、全部传递依赖模块（本地路径、Git、预编译 `.zpkg`、标准库与运行时）及各模块 `res/` 静态资源打包为可搬迁静态可执行产物。产物名固定使用 `[package].name`（Windows 自动追加 `.exe`，macOS/Linux 无后缀），严格输出在对应模块的 `<appRoot>/build/out/<target-triple>/<profile>/` 下（应用打包不接受 `-o` 与 `--thin`）：

```sh
# 应用根目录零参数打包（默认 --release、静态链接、embed 单文件自包含，产物不含开发源码/语义索引）
zeno package

# 可选参数：切换 Debug（静态链接，macOS 伴生 <name>.dSYM）、外置 .zres 资源包、旁路符号、分发归档、覆盖已有产物或干跑
zeno package [path] [--target <triple>] [--debug] [--release] \
  [--res-mode embed|external] [--emit-symbols] [--archive] [--force] [--no-verify] [--dry-run] [--jobs <N>] [--json]
```

- **`embed` 模式（默认）**：多模块原始字节 `ZPKC` v1 资源镜像经纯 Zeno 最小目标文件生成器（ELF64 / Mach-O64 / COFF64，零重定位、绕过 LLVM IR 与 ThinLTO）直接链接进只读数据段（`.rodata` / `__TEXT,__const` / `.rdata`）。
- **`external` 模式（`[resources].mode = "external"` 或 `--res-mode external`）**：同目录产出静态可执行文件 `<name>[.exe]` 与旁路 `<name>.zres`，可执行文件入口通过 `runtime.res.bindExternalHash(h0, h1, h2, h3)` 直接绑定目标 `.zres` 的 256 位内容摘要，运行时按可执行文件路径自动定位同目录 `<exeStem>.zres` 并一次性只读 `mmap`；若同级 `.zres` 缺失或版本不匹配，运行时立即拒绝挂载（显式 `ZENO_RES_FILE` 覆盖除外），`std.res.verifyAll()` 同步校验完整负载哈希。
- **旁路调试符号（`--emit-symbols`）与分发归档（`--archive`）**：Release 默认不输出调试符号；传 `--emit-symbols` 可额外生成同目录旁路 `<name>.dSYM`（macOS）/ `<name>.debug`（Linux）用于线上崩溃符号化，同时对主可执行文件执行 debug strip 保持体积极致精简；传 `--archive` 在输出目录生成 `<name>-<triple>-<profile>.tar.gz`（Windows 为 `.zip`）及标准 SHA-256 `<archive>.sha256`，归档内严格仅含运行时可执行文件与（`external` 模式下的）同级 `.zres`，绝不含调试符号。
- **固定 `res/`、零压缩原样存储与运行时零拷贝**：每个包资源固定来自 `<pkgRoot>/res/`，按 `<pkgName>/<posixRelPath>` 隔离，`std.res.open` / `appOpen` 返回 16 字节 `ResData` 直接指向 `.rodata`/`mmap`（零堆分配、无锁 O(log N) 二分查找）。

---

## 9. 原生 SDK 打包与工具链生命周期管理（`zeno toolchain`）

工具链目录采用 `layout = 3`（[sdkPublish.zn](../../compiler/engine/src/driver/sdkPublish.zn) + [toolchainCmd.zn](../../compiler/engine/src/cli/toolchainCmd.zn)）：

```text
zeno-sdk-<triple>/
├── toolchain.toml                          # layout = 3, host, pkg_abi = "zeno-pkg-abi-1", llvm_major, container_format = "ZPKC-1", components
├── CHECKSUMS.sha256                        # 全目录确定性 FIPS SHA-256 校验清单
├── CHECKSUMS.sig                           # [可选] 纯 Zeno RFC 8032 Ed25519 签名
├── bin/zeno[.exe]                          # 原生统一 CLI
├── libexec/
│   ├── zeno-llvm-worker[.exe]              # [可选 Full 组件] 相对 rpath 隔离 LLVM 执行器
│   └── lld (+ ld64.lld / ld.lld / lld-link)# [可选 Full 组件] 内嵌 lld 回退
├── lib/                                    # [可选 Full 组件] libLLVM-23 与 liblld* 共享库
├── targets/<triple>/
│   ├── target.toml                         # triple, pkg_abi, profiles, variants, packages, content sha256
│   ├── sysroot/                            # [可选] 跨目标 C/CRT sysroot
│   ├── runtime/libzeno-runtime.{a,bc}      # 宿主运行时静态库与纯净 ThinLTO Bitcode
│   └── packages/{core,runtime,alloc,std}.zpkg  # 统一 ZPKC v1 容器（含 native FullDebug、纯净 bitcode ThinLTO 与 sources/）
└── sources/stdlib/{core,runtime,alloc,std}/    # 顶层标准库源码镜像（兼容直接浏览与缺包回退重建）
```

由于 `objects/native/` 已统一包含完整 DWARF，SDK 打包不再执行冗余的 `hosted:debug-g` 第三趟构建，单套 `hosted:debug` 与 `hosted:release`（及可选 `freestanding:{debug,release}`）即可完整覆盖无 `-g` 与 `-g` 场景。常用命令：

```sh
zeno toolchain keygen -o release.key [--force] [--json]
zeno toolchain info [dir] [--json]
zeno toolchain verify [dir] [--public-key <hex|file>] [--json]
zeno toolchain install <dir|archive|url|tag> [--name <name>] [--dir <base>] [--public-key <hex|file>] [--no-activate] [--force] [--json]
zeno toolchain shim [--dir <dir>] [--json]
zeno toolchain list [--json]
zeno toolchain use <name-or-path> [--json]
zeno toolchain target list [dir] [--json]
zeno toolchain target add <dir|archive|url|triple> [--toolchain <dir>] [--force] [--json]
zeno toolchain pack --compiler out/bootstrap/zeno --stdlib lib/zeno -o out/host-sdk \
  [--llvm-worker out/debug/zeno-llvm-worker --bundle-llvm --bundle-lld] \
  [--sysroot /path/to/sysroot] [--sign-key release.key] \
  [--split-target out/target-sysroot] [--force] [--json]
```

---

## 10. 最终验收标准

| 维度 | 验收指标 | 验证入口 |
| --- | --- | --- |
| **编译复用** | 预编译 `.zpkg` 正常命中时，上游源码解析数 = 0、重编译包数 = 0、重编对象数 = 0 | `scripts/test_compiled_package.py` |
| **性能与 ThinLTO** | 完整保留跨包 Release `-O3` ThinLTO，冷/热缓存与增量构建结果一致，编译与链接无退化 | `scripts/test_compiler_incremental_ir.py`、`scripts/test_build_pipeline.py` |
| **IDE / LSP** | 跨 `.zpkg` 跳转定义、查找引用、补全、悬停可用，多包同名文件（如 `src/util.zn`）零误跳 | `scripts/test_lsp_navigation.py` |
| **Debug 调试** | 跨包（Application ↔ 第三方 `.zpkg` ↔ `std`）断点、单步、调用栈、**参数与局部变量查看**全部可用（含静态与 Debug `.dylib` 模式） | `scripts/test_bridge_and_debug.py`（含真实 LLDB 验证） |
| **Release 精简** | `.zpkg` 的 `objects/bitcode/` 与默认 Release 应用零 `!dbg`、零 `.dSYM`，体积精简且 ThinLTO 最优 | `scripts/test_bridge_and_debug.py`、`scripts/test_compiled_package.py` |
| **应用体积** | `zeno package` Release 应用产物精简自包含，不含开发期源码、语义索引，不内嵌独立 `.dSYM` | `scripts/test_compiled_package.py` |
| **用户体验** | Library 仅有一种完整 `.zpkg` 发布格式，无须选择调试或 profile 变体；SDK 消除 `debug-g` 重复产物 | `scripts/test_compiled_package.py`、`scripts/toolchain_sdk.py` |
