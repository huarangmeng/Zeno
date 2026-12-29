# 可发布编译包与目标工具链（SDK Layout 2 / 拆分格式 v3）

当前发布格式采用三层物理拆分：语义接口产物 `ZPKA`（版本 3）、独立 HIR 模板块 `ZPKT`（版本 1）、语义索引 `ZPKI`（版本 3）与轻量代码变体清单 `ZPKV`（版本 1）。工具链安装目录是只读输入（`layout = 2`，向后兼容 `layout = 1` 种子）。宿主决定 `bin/zeno` 与可选 `libexec/zeno-daemon` 如何运行；工程选定的目标决定布局、ABI、标准包与运行时。编译包的身份与绝对路径、用户缓存目录、构建机目录及构建机 `clang` 二进制哈希无关。

```text
zeno-sdk-<triple>/
├── toolchain.toml                          # layout = 2, version, commit, host, llvm_major, artifact_format, components
├── bin/zeno[.exe]                          # 原生统一 CLI（内置 `zeno package` / `zeno clean`）
├── libexec/zeno-daemon[.exe]               # [可选 Full 组件] 配合 lib/libLLVM-* 相对 rpath 搬迁
├── lib/libLLVM-23.{dylib,so}               # [可选 Full 组件]
├── targets/<triple>/
│   ├── target.toml                         # triple, abi_version, variants = ["debug", "release"], content sha256
│   ├── runtime/libzeno-runtime.{a,bc}
│   └── packages/{core,runtime,alloc,std}.zpkg/
│       ├── Zeno.toml
│       ├── source.id
│       ├── artifact/
│       │   ├── idx/<checkKey>.zpi          # 语义索引（ZPKI v3）
│       │   ├── var/<portableKey>.zpv       # 便携代码变体清单（ZPKV v1，Debug/Release 各一份）
│       │   └── blk/<h2>/<semHash>.zpa      # 每包唯一语义接口（Check/Debug/Release 共享）
│       │   └── blk/<h2>/<tmplHash>.zpt     # 每包唯一 HIR 模板区（零拷贝切片，空则省略）
│       └── objects/<key64>.zobj            # 扁平发布对象（无 256 路扇出、无 .irh、无 tmp/）
└── sources/stdlib/{core,runtime,alloc,std}/
```

## 语义、模板与便携代码变体边界

- **语义层（`ZPKA` v3）** 与 **模板层（`ZPKT` v1）** 不含 `releaseMode`、`clangDigest` 或 `ObjectManifest`，因此在 `check`、Debug 与 Release 之间 100% 共享唯一一份不可变内容块（消除重复 `.zpa` 与 `runtime.zpkg` 孤儿块）。加载时模板块只读进入单个 `Shared<Buffer>`，每条模板通过 `ImageSlice` 零拷贝引用各自偏移范围；纯接口查询可跳过 `.zpt` 解码。
- **代码变体层（`ZPKV` v1）** 区分本地增量变体键与发布态**便携变体键（`portableObjKey`）**：
  - 本地增量缓存仍使用含本地 `clangDigest` 与常驻后端摘要的精确 `objKey`（`ZPKA_OBJ_KEY_V4`，显式编码 `debug` / `release` profile）；
  - 发布态 `.zpkg` 仅打包 `isPortable = true` 变体，其键仅依赖 `(checkKey, profile, portableCompileTag, abiCompatTag)`（`ZPKV_PORTABLE_KEY_V2`）——原生非 LTO 对象绑定 `"native-obj-v1"`，ThinLTO Bitcode 绑定 `"llvm-bc-<major>"`，完全解耦构建机 `clang` 精确哈希与 `zeno-daemon` 哈希，跨机消费 100% 命中。
- 普通构建不修改安装目录；需要源码回退重建时，默认写入全局共享缓存 `~/.zeno/cache/v1/packages/<pkgName>/`（显式 `--cache-dir` 时隔离写入 `<dir>/build/deps/<pkgName>/`）。移除源码不得影响完整且匹配的发布包；目标运行时不允许跨目标搜索。

## 第三方库打包（`zeno package`）

第三方库发布能力内置于编译器驱动（`compiler/src/driver/packagePublish.zn`）与原生 `zeno` CLI（零 Python 依赖）。在库包根目录执行零参数命令即可完成打包与全新缓存自验：

```sh
# 1. 库作者零参数打包（默认当前包根目录、当前 SDK/宿主目标、同时产出 debug 与 release 分层产物）
zeno package

# 2. 完整规范用法
zeno package [path] [--target <triple>] [--debug] [--release] [-o <out>] \
  [--force] [--verify | --no-verify] [--dry-run] [--jobs <N>] [--json]
```

默认输出按 `<target-triple>/<profile>` 分层落在模块自身的 `build/out/` 下（从 `Zeno.toml` 自动读取 `name` 与 `version`；未配置 `version` 时默认 `"0.0.0"`，不强求用户手写）：

```text
<pkgRoot>/build/out/
└── <target-triple>/
    ├── debug/
    │   └── <name>-<version>.zpkg           # 仅含 debug 便携变体与对应扁平对象
    └── release/
        └── <name>-<version>.zpkg           # 仅含 release 便携变体与对应扁平对象
```

- `--debug` / `--release`：单独选择生成 `debug` 或 `release` 分层产物；未指定或同时指定两者时分别输出到 `debug/` 与 `release/`。
- `--target <triple>`：显式指定目标三元组；未指定时按 `ZENO_HOST_TRIPLE` → 清单 `[target].triple` → 安装版 SDK `toolchain.toml` 的 `host` → 宿主默认目标顺序解析。
- `-o <out>`：
  - 传入目录路径（不以 `.zpkg` 结尾）时，按 `<out>/<target>/<profile>/<name>-<version>.zpkg` 分层输出；
  - 传入 `.zpkg` 路径（如 `-o vendor/kit.zpkg`）时，将所选 profile（默认同时含 `debug` 与 `release`）打包为单个共享 `.zpa`/`.zpt` 的合并 `.zpkg` 闭包，便于消费方直接声明 `kit = { path = "vendor/kit.zpkg" }`。
- `--force`：目标 `.zpkg` 已存在时默认拒绝覆盖并退出 `1`；显式 `--force` 在新产物构建且自验通过后原子替换，失败不破坏旧产物。
- `--verify` / `--no-verify`：默认开启全新缓存消费方自验（断言无源码闭包 `packages_reused >= closure_packages`），`--no-verify` 可显式跳过；`--dry-run` 仅解析包图与目标/输出规划，不执行构建或写盘。
- 递归收集离线路径依赖到 `deps/`，剥离 `[workspace]`/`[tests]`/`[benchmark]` 并重写相对依赖路径，计算 `package.id` 内容摘要。消费工程在 `[dependencies]` 中写 `kit = { path = "vendor/kit.zpkg" }`（或直接指向 `build/out/<triple>/<profile>/<name>-<version>.zpkg`）即可照常 `use kit.lib`、`zeno check`、`zeno search --deps` 与 `zeno build [--debug|--release]`。

## SDK 打包与复现

从最终编译器生成并打包 SDK（支持 Apple Silicon macOS、`x86_64`/`aarch64` Linux 与 `x86_64-pc-windows-gnu` Windows）：

```sh
python3 scripts/toolchain_sdk.py pack \
  --compiler out/bootstrap/zeno \
  --dest out/host-sdk \
  --archive out/zeno-sdk-<triple>.tar.gz
```

可选附加 `--daemon out/debug/zeno-daemon --bundle-llvm` 生成包含常驻进程内 `libLLVM` 后端的 Full SDK。打包器会断言每个标准包仅有 1 份 `.zpa`、至多 1 份 `.zpt`、无 `.irh` 和 `artifact/tmp`，并在发布前搬迁目录、移开源码、撤销写权限执行 `check` 与 Debug/Release 泛型验收及单包回退测试。

验收入口：`python3 scripts/test_compiled_package.py --compiler <zeno>` 与 `python3 scripts/toolchain_sdk.py bench --sdk out/host-sdk --project examples/hello.zn --runs 5`。
