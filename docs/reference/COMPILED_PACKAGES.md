# 可发布编译包与目标工具链（SDK Layout 3 / `ZPKC` v1 LZ4 单文件容器）

当前发布格式采用**单文件随机访问压缩容器 `ZPKC` v1**（按条目自动启用纯 Zeno LZ4 块压缩，配合单次打开 `ZpkgArchiveReader` 复用索引；内部承载拆分格式 v3：`ZPKA` v3 语义接口、`ZPKT` v1 独立 HIR 模板、`ZPKI` v3 语义索引、`ZPKV` v1 便携代码变体与扁平 `objects/*.zobj`），工具链目录采用 `layout = 3`。宿主决定 `bin/zeno`、可选隔离执行器 `libexec/zeno-llvm-worker` 与可选内嵌 `libexec/lld` 如何运行；工程选定的目标决定布局、ABI、标准包、可选 C/CRT sysroot 与运行时。编译包的身份与绝对路径、用户缓存目录、构建机目录、构建机 `clang` 精确哈希及补丁版编译器二进制哈希无关。

```text
zeno-sdk-<triple>/
├── toolchain.toml                          # layout = 3, host, pkg_abi = "zeno-pkg-abi-1", llvm_major, container_format = "ZPKC-1", components
├── CHECKSUMS.sha256                        # 全目录确定性 FIPS SHA-256 校验清单（`zeno toolchain verify` / `shasum -a 256 -c` 校验）
├── CHECKSUMS.sig                           # [可选] 纯 Zeno RFC 8032 Ed25519 签名（`ed25519:<pubHex>:<sigHex>`）
├── bin/zeno[.exe]                          # 原生统一 CLI（内置 `zeno package` / `zeno toolchain` / `zeno clean`）
├── libexec/
│   ├── zeno-llvm-worker[.exe]              # [可选 Full 组件] 配合 lib/libLLVM-* 相对 rpath 搬迁（SHM 零拷贝 Debug/Release Bitcode 与隔离 MCJIT）
│   └── lld (+ ld64.lld / ld.lld / lld-link)# [可选 Full 组件] 环境版本匹配优先、缺失/版本不符时自动回退内嵌 lld，支持直接调用 lld 零 clang 链接
├── lib/                                    # [可选 Full 组件] libLLVM-23 与 liblld* 共享库（相对 rpath）
├── targets/<triple>/                       # 亦可拆分为独立 `zeno-target-<triple>.tar.{gz,zst}` 离线/在线安装
│   ├── target.toml                         # triple, pkg_abi, profiles, variants, packages, content sha256
│   ├── sysroot/                            # [可选] 跨目标 C/CRT sysroot（`--sysroot <dir>`，`directLink` 自动注入 `--sysroot`）
│   ├── runtime/libzeno-runtime.{a,bc}
│   └── packages/{core,runtime,alloc,std}.zpkg  # 单文件 ZPKC v1 LZ4 容器（含 hosted debug/release/debug-g 与 freestanding 变体）
└── sources/stdlib/{core,runtime,alloc,std}/    # 源码映射供 LSP 跳转与缺包回退重建
```

## 单文件 `ZPKC` v1（LZ4）容器与单次打开索引读取器

每个 `.zpkg` 是单个 8 字节对齐的随机访问容器（`compiler/src/cache/zpkgContainer.zn` + `compiler/src/cache/lz4.zn`）：
- 64 字节固定头：`"ZPKC"` 魔数、版本 `1`、条目数、目录表偏移/长度、以及覆盖全部载荷+目录表的完整 `Hash256` 校验和。
- 按条目自动 LZ4 压缩：条目 ≥ 64B 且压缩可节省 ≥ 16B 时写入 `codec = 1`（LZ4），否则原样存储 `codec = 0`；目录表记录 `offset`、`storedLen`、`rawLen`、`codec` 与解压后明文 `Hash256`。
- `ZpkgArchiveReader` 单次打开：打开 `.zpkg` 一次即缓存句柄与目录表，一次包加载内的 `.zpv`、全部 `.zobj`、`.zpa`、`.zpt` 共享同一文件句柄与索引（从每包 ~10 次 `open()` 降至 1 次）。
- 扁平内部路径（零 `artifact/blk/<h2>/` 256 路扇出、零 `.irh`、零 `.zn`、零 `tmp/`）：
  - `Zeno.toml`、`source.id`、`package.id`
  - `artifact/idx/<portableCheckKey>.zpi`（`ZPKI` v3）
  - `artifact/var/<portableObjKey>.zpv`（`ZPKV` v1）
  - `artifact/sem/<semHash>.zpa`（`ZPKA` v3，Check/Debug/Release/`-g` 共享唯一副本）
  - `artifact/tmpl/<tmplHash>.zpt`（`ZPKT` v1，零拷贝切片，空则省略）
  - `objects/<key64>.zobj`（扁平对象块）
  - `res/<posixRelPath>`（可选：当库包存在 `res/` 资源时自动携带，供消费方 App 零重压合并）
  - 胖包模式（默认）：`deps/<depName>.zpkg/...` 打包在同一单文件 `.zpkg` 内，通过虚拟路径 `<archive>.zpkg!/deps/<depName>.zpkg` 透明解析。
  - 瘦包模式（`--thin`）：依赖写入全局内容寻址仓库 `~/.zeno/cache/v1/zpkg/<pkgId>.zpkg`（可通过 `ZENO_ZPKG_CAS_DIR` 覆盖），主 `.zpkg` 零 `deps/` 嵌入并在 `Zeno.toml` 中引用 `{ path = "cas:<pkgId>.zpkg" }`，天然消除菱形依赖重复。

## 解耦的发布态包 ABI（`publishedPackageAbiVersion`）

- **本地可变缓存**（`<pkg>/build/`、`~/.zeno/cache/v1/packages/`）继续使用精确的编译器可执行文件摘要 `compilerDigest` 与本地 `clangDigest`（`checkKey` + `objKey`），确保编译器源码改动立即失效本地缓存。
- **发布态不可变 `.zpkg`**（SDK 标准包与第三方库）使用显式语义 ABI 版本 `publishedPackageAbiVersion = "zeno-pkg-abi-1"` 计算 `portableCheckKey` 与 `portableObjKey`：
  - 原生非 LTO 对象绑定 `"native-obj-v1"`，ThinLTO Bitcode 绑定 `"llvm-bc-<major>"`；
  - 仅在语义序列化、模板、调用约定或布局发生不兼容变更时递增 `publishedPackageAbiVersion`；CLI/LSP/诊断/格式化补丁升级不会导致第三方 `.zpkg` 生态失效。

## 零外部 `clang` 流水线与智能 `lld` 链接器驱动

1. **隔离 Worker Release ThinLTO Bitcode**：`zeno-llvm-worker`（`libLLVM-23`）在 `ZENO_INPROC_RELEASE=1` 或 `ZENO_NO_CLANG=1` 下可直接经 `SharedMemory` 零拷贝运行 `thinlto-pre-link<O3>` 并产出 Bitcode，无需调用外部 `clang`。
2. **直接 `lld` 链接驱动**（`compiler/src/backend/directLink.zn`）：在 `--linker=direct-lld`、`ZENO_LINK_DRIVER=lld`、`ZENO_NO_CLANG=1` 或宿主缺少 `clang` 时，直接调用 `ld64.lld`（macOS `SDKROOT`）或 `ld.lld`（Linux 宿主 CRT / `<sdk>/targets/<triple>/sysroot/` / freestanding `-nostdlib -static`），全程零 `clang` 依赖。
3. **智能 `lld` 发现优先级**（`compiler/src/backend/linkConfig.zn`）：
   - 显式 `--linker` / `ZENO_LINKER`（`direct-lld` 直接调用 `lld`；`bundled` 强制使用 SDK 内嵌 `<sdk>/libexec/<lld>`；`lld` 触发智能 `lld` 解析）；
   - 显式环境变量 `ZENO_LLD=<绝对路径>`；
   - **环境变量 / `PATH` 优先**：搜索系统 `ld64.lld` / `ld.lld` / `ld.lld-<major>` / `lld-link`（及 macOS Homebrew 路径）；当 SDK 声明 `llvm_major` 且携带内嵌 `libexec/<lld>` 时，校验系统 `lld --version` 主版本一致后优先采用系统 `lld`；
   - **SDK 内嵌回退**：系统缺失 `lld` 或主版本不匹配时，自动回退到 `<sdk>/libexec/<lld>`；
   - 平台默认回退（Linux 非 ThinLTO 优先 `mold` → `wild` → `lld`，macOS 无 `ld64.lld` 时回退 Apple `ld`）。

## 远程内容寻址构建缓存（`ZENO_REMOTE_CACHE`）

通过环境变量即可为 CI/团队开启内容寻址共享构建缓存（`compiler/src/cache/remoteCache.zn`），所有拉取的 `.zobj` / `.zpa` / `.zpt` / `.zpi` / `.zpv` 均经本地加密校验后水合落盘：
- `ZENO_REMOTE_CACHE=file:///shared/zeno-cas` 或 `https://cache.example.com/zeno/v1`
- `ZENO_REMOTE_CACHE_TOKEN=<bearer-token>`（可选 HTTP Bearer 鉴权）
- `ZENO_REMOTE_CACHE_READONLY=1`（只读消费模式，禁止回写）

## 第三方库打包（`zeno package`）

第三方库发布能力内置于编译器驱动（`compiler/src/driver/packagePublish.zn`）与原生 `zeno` CLI（零 Python 依赖）。在库包根目录执行零参数命令即可完成单文件 `ZPKC` v1 打包与全新缓存自验：

```sh
# 1. 库作者零参数打包（默认当前包根目录、当前 SDK/宿主目标、产出 debug 与 release 分层单文件 .zpkg）
zeno package

# 2. 完整规范用法（支持 --thin 瘦包 + CAS 去重）
zeno package [path] [--target <triple>] [--debug] [--release] [-o <out>] \
  [--thin] [--force] [--verify | --no-verify] [--dry-run] [--jobs <N>] [--json]
```

默认输出按 `<target-triple>/<profile>` 分层落在模块自身的 `build/out/` 下（从 `Zeno.toml` 自动读取 `name` 与 `version`；未配置 `version` 时默认 `"0.0.0"`）：

```text
<pkgRoot>/build/out/
└── <target-triple>/
    ├── debug/
    │   └── <name>-<version>.zpkg           # 单文件 ZPKC v1（仅含 debug 便携变体与传递 deps/ 闭包）
    └── release/
        └── <name>-<version>.zpkg           # 单文件 ZPKC v1（仅含 release 便携变体与传递 deps/ 闭包）
```

- `-o <out>`：目录路径按 `<out>/<target>/<profile>/<name>-<version>.zpkg` 分层输出；`.zpkg` 文件路径（如 `-o vendor/kit.zpkg`）输出共享 `.zpa`/`.zpt` 的多变体合并单文件 `.zpkg`。
- `--force` / `--verify` / `--no-verify` / `--dry-run` 语义保持不变；消费工程在 `[dependencies]` 中写 `kit = { path = "vendor/kit.zpkg" }` 即可无缝支持 `check`、`search --deps`、`test` 与 `build [--debug|--release] [-g] [--jobs 1]`（Release 大型库包亦自动携带 8/16/32 个确定性 ThinLTO `.zobj` CGU，依赖图拒绝依赖 `kind = "application"` 的包），且单字节篡改即被校验拒绝。

## 应用打包与多模块资源体系（`zeno package` + `std.res`）

在 `kind = "application"` 的 `Zeno.toml` 目录执行 `zeno package`（或传 `[path]`）可将主模块、全部传递依赖模块（本地路径、Git、预编译 `.zpkg`、标准库与运行时）及各模块 `res/` 静态资源打包为可搬迁静态可执行产物。产物名固定使用 `[package].name`（Windows 自动追加 `.exe`，macOS/Linux 无后缀），严格输出在对应模块的 `<appRoot>/build/out/<target-triple>/<profile>/` 下（应用打包不接受 `-o` 覆盖输出路径）：

```sh
# 应用根目录零参数打包（默认 --release、静态链接、embed 单文件自包含）
zeno package

# 可选参数：切换 Debug（强制静态链接）、外置 .zres 资源包、覆盖已有产物或干跑
zeno package [path] [--target <triple>] [--debug] [--release] \
  [--res-mode embed|external] [--force] [--no-verify] [--dry-run] [--jobs <N>] [--json]
```

默认产物结构（位于 `<appRoot>/build/out/<target-triple>/<profile>/`）：
- **`embed` 模式（默认）**：单个可搬迁原生可执行文件 `<name>[.exe]`，多模块汇总后的原始字节 `ZPKC` v1 资源镜像经纯 Zeno 最小目标文件生成器（ELF64 / Mach-O64 / COFF64，零重定位、绕过 LLVM IR 与 ThinLTO）直接链接进只读数据段（`.rodata` / `__TEXT,__const` / `.rdata`）。
- **`external` 模式（`[resources].mode = "external"` 或 `--res-mode external`）**：同目录产出静态可执行文件 `<name>[.exe]` 与旁路 `<name>.zres`（原始字节 `ZPKC` v1 容器）；运行时通过可执行文件路径自动定位同目录 `<exeStem>.zres` 并一次性只读 `mmap`（Windows `MapViewOfFile`）。

性能与增量契约：
- **固定 `res/` 目录与零压缩原样存储**：每个包的资源固定读取 `<pkgRoot>/res/`，全部按原始字节原样封装（不做自动压缩，需要压缩的资源由开发者预先压缩后放入 `res/`），编译期零压缩 CPU 开销；
- **编译期正交解耦**：`res/` 不进入任何模块源码/语义/代码缓存键；改代码时通过 `(relPath, mtime, size)` 轻量指纹复用已有 `.zres`/`.o`；改资源时 0 源码重编；普通 `zeno build`（Debug）在总资源超过 4 MiB 时自动走缓存旁路 `.zres` 避免大块只读段拖慢链接；来自 `.zpkg` 的 `res/*` 直接 raw-copy 合并；
- **运行时 100% 零拷贝只读视图**：`embed` 与 `external` 统一映射为不可变 `(ptr, len)` 内存区间，启动阶段零扫描（`runtime.res.initEmbedded` 仅记起止指针），首次访问经无锁 CAS 建立字典序固定步长只读索引表，此后多线程完全无锁 O(log N) 二分查找；`std.res.open` / `appOpen` 返回 16 字节 `ResData` 直接指向 `.rodata`/`mmap`（零堆分配、零拷贝）。
- **命名空间隔离**：全部资源统一按 `<pkgName>/<posixRelPath>` 寻址，容器内记录 `.zeno-res-root` 供 `std.res.app(...)` / `appText(...)` / `appOpen(...)` 便捷访问根应用自身资源；默认 `--verify` 对搬迁后的产物执行静态依赖与资源容器完整性校验。

## 原生 SDK 打包与工具链生命周期管理（`zeno toolchain`）

SDK 打包、完整性校验与离线目标 sysroot 管理完全内置于编译器驱动（`compiler/src/driver/sdkPublish.zn`）与 `zeno toolchain` 子命令（`compiler/src/cli/toolchainCmd.zn`，零 Python 二进制解码器）：

```sh
# 生成纯 Zeno RFC 8032 Ed25519 签名密钥对（私钥 0600 + .pub 公钥）
zeno toolchain keygen -o release.key [--force] [--json]

# 检查已安装工具链元信息、目标变体、sysroot 与项目 zeno-toolchain.toml 锁定
zeno toolchain info [dir] [--json]

# 校验 CHECKSUMS.sha256、Ed25519 CHECKSUMS.sig（可指定公钥强制校验）、target.toml 与全部 ZPKC v1 容器
zeno toolchain verify [dir] [--public-key <hex|file>] [--json]

# 校验并安装 SDK（支持本地目录、.tar.gz/.tar.zst/.zip、HTTP(S) URL 或 Release tag）
zeno toolchain install <dir|archive|url|tag> [--name <name>] [--dir <base>] \
  [--public-key <hex|file>] [--no-activate] [--force] [--json]

# 安装 ~/.zeno/bin/zeno shim（按 ZENO_TOOLCHAIN > 向上查找 zeno-toolchain.toml > active-toolchain 路由）
zeno toolchain shim [--dir <dir>] [--json]

# 管理 ~/.zeno/toolchains/ 下的多版本工具链
zeno toolchain list [--json]
zeno toolchain use <name-or-path> [--json]

# 列出或安装独立目标 sysroot（支持目录、.tar.gz/.tar.zst/.zip、URL 或目标三元组）
zeno toolchain target list [dir] [--json]
zeno toolchain target add <dir|archive|url|triple> [--toolchain <dir>] [--force] [--json]

# 原生打包 layout = 3 SDK（预编 hosted debug/release/debug-g 与 freestanding core/alloc，
# 并可选内嵌 llvm-worker/libLLVM/lld、跨目标 --sysroot、Ed25519 --sign-key 与独立 --split-target）
zeno toolchain pack --compiler out/bootstrap/zeno --stdlib lib/zeno -o out/host-sdk \
  [--llvm-worker out/debug/zeno-llvm-worker --bundle-llvm --bundle-lld] \
  [--sysroot /path/to/sysroot] [--sign-key release.key] \
  [--split-target out/target-sysroot] [--force] [--json]
```

归档封装入口 `scripts/toolchain_sdk.py pack` 直接委托 `zeno toolchain pack`，并按需产出确定性的 `.tar.gz`、`--archive-zst`（`.tar.zst`）、`--archive-zip`（Windows `.zip`）及 `--split-target-archive`；`scripts/fetch_sdk_seed.py` 优先下载 `.tar.zst` 并自动校验 `CHECKSUMS.sha256`。

验收入口：`python3 scripts/test_compiled_package.py --compiler <zeno>` 与 `python3 scripts/toolchain_sdk.py bench --sdk out/host-sdk --project examples/hello.zn --runs 5`。
