# 包、构建单元与交付

包是版本和交付边界，构建单元是导入权限边界，目标则决定可用能力和二进制兼容性。三者不能用目录包含关系互相代替：同一工作区里的包不会自动获得彼此的导入权，同一包里的基准也不会把宿主能力借给生产源码。

一份清单描述生产、黑盒测试和基准的直接依赖。测试和基准可通过公开接口使用被测包，各自决定还能直接导入谁。依赖闭包用于构建，直接依赖用于名字解析；两者分开，生产包就能被复用，而不必安装其维护者的测试工具。锁定解析结果与稳定包身份，使源码移到另一台机器仍能复现。

交付产物按形态统一收口：

- **SDK（`layout = 3`）**：由 `toolchain.toml`、`CHECKSUMS.sha256`、`bin/zeno`、可选 `libexec/{zeno-llvm-worker,lld}` + `lib/`、按目标拆分的 `targets/<triple>/{runtime,packages/*.zpkg,sysroot}` 与 `sources/stdlib/` 组成；每个标准库 `.zpkg` 以单文件 `ZPKC` v1 统一携带语义索引、共享语义/模板、源码、含完整 DWARF 的 Debug 原生对象与无 `!dbg` 的纯净 Release ThinLTO Bitcode，包身份与安装路径及补丁版编译器解耦。
- **库包（`kind = "library"`）**：只有库包允许作为上游依赖被其他包引用（依赖 `kind = "application"` 会在包解析期直接拒绝）。库包只有一种完整发布格式：`zeno package` 在 `<pkgRoot>/build/out/<triple>/<name>-<version>.zpkg` 产出单文件 `.zpkg`（支持 `--thin` CAS 去重），同时包含语义/模板、源码 `sources/`、原生 Debug（含完整 DWARF）与纯净 Release ThinLTO（无 `!dbg`）对象、依赖闭包与未压缩 `res/`，库开发者与使用者无须选择调试或配置变体；消费方 Application 按自身 Debug / Release 编译模式自动选用对应对象。
- **应用包（`kind = "application"`）**：应用统一负责消费上游 `.zpkg`、执行跨包 ThinLTO 并交付最终二进制与调试符号。在 `Zeno.toml` 所在目录执行 `zeno package`，将主模块、全部传递依赖及多模块 `res/` 合并打包为可搬迁静态可执行产物，固定输出至 `<appRoot>/build/out/<triple>/<profile>/<name>[.exe]`（默认 `release`；资源默认 `embed` 直嵌只读段，可选 `external` 在同目录生成 `<name>.zres` 运行时只读 `mmap`；发布应用不自动携带开发期源码、语义索引或将独立调试符号塞进主二进制）。
- **静态资源（`res/`）**：固定位于每个包根目录 `res/`，按原始字节存储（不做自动压缩），按 `<pkgName>/<path>` 命名空间隔离，运行时经 `std.res` 提供零拷贝只读访问。

## 一份清单，三个导入范围

这是 [alloc 清单](../lib/zeno/alloc/Zeno.toml)中与依赖有关的部分：

```toml
[dependencies]
core = "builtin"

[tests.dependencies]
core = "builtin"
std = "builtin"

[benchmark.dependencies]
std = "builtin"
```

`src/` 可以显式导入 `core`，不能因为测试要用断言就导入 `std.test`。`tests/` 自动获得被测包的公开接口，但若测试直接导入 `core`，仍须在自己的表里写出它。`benchmark/` 则能用 `std.time` 测量 `alloc`。这不会形成循环：基准依赖的是生产版 `std`，生产版 `alloc` 没有依赖自己的基准。

普通包也遵循相同规则。`platform = { path = "../platform" }` 中，左边是源码的导入根，右边相对于**声明依赖的那份清单**解析。把两个包都列为 workspace 成员只会让工具统一管理它们，并不授权互相导入。发布消费者只需满足生产依赖，因此即使没有检出维护者的基准工具，仍可使用库。

详见[包解析](reference/PACKAGE.md)、[清单](reference/MANIFEST.md)、[模块](reference/MODULES.md)及[编译包设计与实现状态](reference/COMPILED_PACKAGES.md)。
