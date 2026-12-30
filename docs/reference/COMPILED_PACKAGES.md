# 可发布编译包与目标工具链（SDK Layout 3 / `ZPKC` v1 单文件容器）

当前发布格式采用**单文件随机访问容器 `ZPKC` v1**（内部承载拆分格式 v3：`ZPKA` v3 语义接口、`ZPKT` v1 独立 HIR 模板、`ZPKI` v3 语义索引、`ZPKV` v1 便携代码变体与扁平 `objects/*.zobj`），并配合 `layout = 3` 工具链目录（向后兼容读取 `layout = 1 | 2` 及目录态 `.zpkg`）。宿主决定 `bin/zeno`、`libexec/zeno-daemon` 与可选内嵌 `libexec/lld` 如何运行；工程选定的目标决定布局、ABI、标准包与运行时。编译包的身份与绝对路径、用户缓存目录、构建机目录、构建机 `clang` 精确哈希及补丁版编译器二进制哈希无关。

```text
zeno-sdk-<triple>/
├── toolchain.toml                          # layout = 3, host, pkg_abi = "zeno-pkg-abi-1", llvm_major, stdlib_sources, doc_dir, components
├── CHECKSUMS.sha256                        # 全目录确定性 SHA-256 校验清单（`zeno toolchain verify` 校验）
├── bin/zeno[.exe]                          # 原生统一 CLI（内置 `zeno package` / `zeno toolchain` / `zeno clean`）
├── libexec/
│   ├── zeno-daemon[.exe]                   # [可选 Full 组件] 配合 lib/libLLVM-* 相对 rpath 搬迁
│   └── lld (+ ld64.lld / ld.lld / lld-link)# [可选 Full 组件] 环境版本匹配优先、缺失/版本不符时自动回退内嵌 lld
├── lib/                                    # [可选 Full 组件] libLLVM-23 与 liblld* 共享库（相对 rpath）
├── targets/<triple>/                       # 亦可拆分为独立 `zeno-target-<triple>.tar.gz` 离线安装
│   ├── target.toml                         # triple, pkg_abi, profiles, variants, packages, content sha256
│   ├── runtime/libzeno-runtime.{a,bc}
│   └── packages/{core,runtime,alloc,std}.zpkg  # 单文件 ZPKC v1 容器（含 hosted debug/release/debug-g 与 freestanding 变体）
└── sources/stdlib/{core,runtime,alloc,std}/    # 源码映射供 LSP 跳转与缺包回退重建
```

## 单文件 `ZPKC` v1 容器与扁平内部布局

每个 `.zpkg` 是单个 8 字节对齐的随机访问容器（`compiler/src/cache/zpkgContainer.zn`）：
- 64 字节固定头：`"ZPKC"` 魔数、版本 `1`、条目数、目录表偏移/长度、以及覆盖全部载荷+目录表的完整 `Hash256` 校验和。
- 按需读取：打开文件仅执行两次定向 `seek + read`（读头+目录表，二分查找目标条目后仅读所需区间），无需解压或扫描整包，并逐条校验 `Hash256`。
- 扁平内部路径（零 `artifact/blk/<h2>/` 256 路扇出、零 `.irh`、零 `.zn`、零 `tmp/`）：
  - `Zeno.toml`、`source.id`、`package.id`
  - `artifact/idx/<portableCheckKey>.zpi`（`ZPKI` v3）
  - `artifact/var/<portableObjKey>.zpv`（`ZPKV` v1）
  - `artifact/sem/<semHash>.zpa`（`ZPKA` v3，Check/Debug/Release/`-g` 共享唯一副本）
  - `artifact/tmpl/<tmplHash>.zpt`（`ZPKT` v1，零拷贝切片，空则省略）
  - `objects/<key64>.zobj`（扁平对象块）
  - `deps/<depName>.zpkg/...`（传递依赖闭包直接打包在同一单文件 `.zpkg` 内，通过虚拟路径 `<archive>.zpkg!/deps/<depName>.zpkg` 透明解析）

## 解耦的发布态包 ABI（`publishedPackageAbiVersion`）

- **本地可变缓存**（`<pkg>/build/`、`~/.zeno/cache/v1/packages/`）继续使用精确的编译器可执行文件摘要 `compilerDigest` 与本地 `clangDigest`（`checkKey` + `objKey`），确保编译器源码改动立即失效本地缓存。
- **发布态不可变 `.zpkg`**（SDK 标准包与第三方库）使用显式语义 ABI 版本 `publishedPackageAbiVersion = "zeno-pkg-abi-1"` 计算 `portableCheckKey` 与 `portableObjKey`：
  - 原生非 LTO 对象绑定 `"native-obj-v1"`，ThinLTO Bitcode 绑定 `"llvm-bc-<major>"`；
  - 仅在语义序列化、模板、调用约定或布局发生不兼容变更时递增 `publishedPackageAbiVersion`；CLI/LSP/诊断/格式化补丁升级不会导致第三方 `.zpkg` 生态失效。

## 智能 `lld` 链接器发现与内嵌回退

链接阶段（`compiler/src/backend/linkConfig.zn`）按以下优先级解析快速链接器：
1. 显式 `--linker` / `ZENO_LINKER`（`bundled` 强制使用 SDK 内嵌 `<sdk>/libexec/<lld>`；`lld` 触发智能 `lld` 解析）；
2. 显式环境变量 `ZENO_LLD=<绝对路径>`；
3. **环境变量 / `PATH` 优先**：搜索系统 `ld64.lld` / `ld.lld` / `ld.lld-<major>` / `lld-link`（及 macOS Homebrew 路径）；当 SDK 声明 `llvm_major` 且携带内嵌 `libexec/<lld>` 时，校验系统 `lld --version` 主版本与 `llvm_major` 一致后优先采用系统 `lld`；
4. **SDK 内嵌回退**：系统缺失 `lld` 或主版本不匹配时，自动回退到 `<sdk>/libexec/<lld>`；
5. 平台默认回退（Linux 非 ThinLTO 优先 `mold` → `wild` → `lld`，macOS 无 `ld64.lld` 时回退 Apple `ld`）。

## 第三方库打包（`zeno package`）

第三方库发布能力内置于编译器驱动（`compiler/src/driver/packagePublish.zn`）与原生 `zeno` CLI（零 Python 依赖）。在库包根目录执行零参数命令即可完成单文件 `ZPKC` v1 打包与全新缓存自验：

```sh
# 1. 库作者零参数打包（默认当前包根目录、当前 SDK/宿主目标、产出 debug 与 release 分层单文件 .zpkg）
zeno package

# 2. 完整规范用法
zeno package [path] [--target <triple>] [--debug] [--release] [-o <out>] \
  [--force] [--verify | --no-verify] [--dry-run] [--jobs <N>] [--json]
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
- `--force` / `--verify` / `--no-verify` / `--dry-run` 语义保持不变；消费工程在 `[dependencies]` 中写 `kit = { path = "vendor/kit.zpkg" }` 即可无缝支持 `check`、`search --deps`、`build [--debug|--release]`，且单字节篡改即被校验拒绝。

## 原生 SDK 打包与工具链生命周期管理（`zeno toolchain`）

SDK 打包、完整性校验与离线目标 sysroot 管理完全内置于编译器驱动（`compiler/src/driver/sdkPublish.zn`）与 `zeno toolchain` 子命令（`compiler/src/cli/toolchainCmd.zn`，零 Python 二进制解码器）：

```sh
# 检查已安装工具链元信息、目标变体与内嵌组件
zeno toolchain info [dir] [--json]

# 校验 CHECKSUMS.sha256、所有 targets/<triple>/target.toml 内容摘要与全部 ZPKC v1 容器
zeno toolchain verify [dir] [--json]

# 管理 ~/.zeno/toolchains/ 下的多版本工具链
zeno toolchain list [--json]
zeno toolchain use <name-or-path> [--json]

# 列出或离线安装独立目标 sysroot（zeno-target-<triple>）
zeno toolchain target list [dir] [--json]
zeno toolchain target add <target-dir> [--toolchain <dir>] [--force] [--json]

# 原生打包 layout = 3 SDK（预编 hosted debug/release/debug-g 与 freestanding core/alloc，
# 并可选内嵌 daemon/libLLVM/lld 与同步拆分独立 target sysroot）
zeno toolchain pack --compiler out/bootstrap/zeno --stdlib lib/zeno -o out/host-sdk \
  [--daemon out/debug/zeno-daemon --bundle-llvm --bundle-lld] \
  [--split-target out/target-sysroot] [--force] [--json]
```

归档封装入口 `scripts/toolchain_sdk.py pack` 直接委托 `zeno toolchain pack`，并按需产出确定性的 `.tar.gz`、`--archive-zst`（`.tar.zst`）、`--archive-zip`（Windows `.zip`）及 `--split-target-archive`；`scripts/fetch_sdk_seed.py` 优先下载 `.tar.zst` 并自动校验 `CHECKSUMS.sha256`。

验收入口：`python3 scripts/test_compiled_package.py --compiler <zeno>` 与 `python3 scripts/toolchain_sdk.py bench --sdk out/host-sdk --project examples/hello.zn --runs 5`。
