# 可发布编译包与目标工具链（SDK Layout 2 / 拆分格式 v3）

当前发布格式采用三层物理拆分：语义接口产物 `ZPKA`（版本 3）、独立 HIR 模板块 `ZPKT`（版本 1）、语义索引 `ZPKI`（版本 3）与轻量代码变体清单 `ZPKV`（版本 1）。工具链安装目录是只读输入（`layout = 2`，向后兼容 `layout = 1` 种子）。宿主决定 `bin/zeno` 与可选 `libexec/zeno-daemon` 如何运行；工程选定的目标决定布局、ABI、标准包与运行时。编译包的身份与绝对路径、用户缓存目录、构建机目录及构建机 `clang` 二进制哈希无关。

```text
zeno-sdk-<triple>/
├── toolchain.toml                          # layout = 2, version, commit, host, llvm_major, artifact_format, components
├── bin/zeno[.exe]                          # 原生统一 CLI（内置 `zeno package` / `zeno clean`）
├── libexec/zeno-daemon[.exe]               # [可选 Full 组件] 配合 lib/libLLVM-* 相对 rpath 搬迁
├── lib/libLLVM-23.{dylib,so}               # [可选 Full 组件]
├── targets/<triple>/
│   ├── target.toml                         # triple, abi_version, variants, content sha256
│   ├── runtime/libzeno-runtime.{a,bc}
│   └── packages/{core,runtime,alloc,std}.zpkg/
│       ├── Zeno.toml
│       ├── source.id
│       ├── artifact/
│       │   ├── idx/<checkKey>.zpi          # 语义索引（ZPKI v3）
│       │   ├── var/<portableKey>.zpv       # 便携代码变体清单（ZPKV v1，Dev/Release 各一份）
│       │   └── blk/<h2>/<semHash>.zpa      # 每包唯一语义接口（Check/Dev/Release 共享）
│       │   └── blk/<h2>/<tmplHash>.zpt     # 每包唯一 HIR 模板区（零拷贝切片，空则省略）
│       └── objects/<key64>.zobj            # 扁平发布对象（无 256 路扇出、无 .irh、无 tmp/）
└── sources/stdlib/{core,runtime,alloc,std}/
```

## 语义、模板与便携代码变体边界

- **语义层（`ZPKA` v3）** 与 **模板层（`ZPKT` v1）** 不含 `releaseMode`、`clangDigest` 或 `ObjectManifest`，因此在 `check`、Dev 与 Release 之间 100% 共享唯一一份不可变内容块（消除重复 `.zpa` 与 `runtime.zpkg` 孤儿块）。加载时模板块只读进入单个 `Shared<Buffer>`，每条模板通过 `ImageSlice` 零拷贝引用各自偏移范围；纯接口查询可跳过 `.zpt` 解码。
- **代码变体层（`ZPKV` v1）** 区分本地增量变体键与发布态**便携变体键（`portableObjKey`）**：
  - 本地增量缓存仍使用含本地 `clangDigest` 与常驻后端摘要的精确 `objKey`；
  - 发布态 `.zpkg` 仅打包 `isPortable = true` 变体，其键仅依赖 `(checkKey, releaseMode, portableCompileTag, abiCompatTag)`——原生非 LTO 对象绑定 `"native-obj-v1"`，ThinLTO Bitcode 绑定 `"llvm-bc-<major>"`，完全解耦构建机 `clang` 精确哈希与 `zeno-daemon` 哈希，跨机消费 100% 命中。
- 普通构建不修改安装目录；需要源码回退重建时，默认写入全局共享缓存 `~/.zeno/cache/v1/packages/<pkgName>/`（显式 `--cache-dir` 时隔离写入 `<dir>/build/deps/<pkgName>/`）。移除源码不得影响完整且匹配的发布包；目标运行时不允许跨目标搜索。

## 当前实现与复现

从最终编译器生成并打包 SDK（支持 Apple Silicon macOS、`x86_64`/`aarch64` Linux 与 `x86_64-pc-windows-gnu` Windows）：

```sh
python3 scripts/toolchain_sdk.py pack \
  --compiler out/bootstrap/zeno \
  --dest out/host-sdk \
  --archive out/zeno-sdk-<triple>.tar.gz
```

可选附加 `--daemon out/dev/zeno-daemon --bundle-llvm` 生成包含常驻进程内 `libLLVM` 后端的 Full SDK。打包器会断言每个标准包仅有 1 份 `.zpa`、至多 1 份 `.zpt`、无 `.irh` 和 `artifact/tmp`，并在发布前搬迁目录、移开源码、撤销写权限执行 `check` 与 Dev/Release 泛型验收及单包回退测试。

第三方库发布入口已原生内置于 `zeno` CLI（零 Python 依赖）：

```sh
zeno package libs/kit -o vendor/kit.zpkg
# 兼容参数写法：
zeno package --project libs/kit --dest vendor/kit.zpkg
```

消费工程在 `[dependencies]` 中写 `kit = { path = "vendor/kit.zpkg" }`，照常 `use kit.lib`。发布命令以同一编译器生成 Dev/Release 便携变体，递归收集离线路径依赖到 `deps/`，剥离 `[workspace]`/`[tests]`/`[benchmark]` 并重写相对依赖路径，计算 `package.id` 后自动用全新缓存自验 Dev/Release 复用。

验收入口：`python3 scripts/test_compiled_package.py --compiler <zeno>` 与 `python3 scripts/toolchain_sdk.py bench --sdk out/host-sdk --project examples/hello.zn --runs 5`。
