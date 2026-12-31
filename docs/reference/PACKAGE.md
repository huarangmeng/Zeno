# 包、工作区与锁文件

本地路径依赖也可以指向只读编译包，例如 `math = { path = "vendor/math.zpkg" }`。发布包内的 `Zeno.toml` 提供身份、别名、依赖与信任配置。消费者按目标、语义配置和代码配置选择产物；没有匹配变体和对应源码时构建失败。工程快照跟踪发布包的内容身份。

包由声明名称、版本和规范化来源确定身份。文件模块和可见性见 [模块规则](MODULES.md)。清单配置见 [Manifest](MANIFEST.md)。

```toml
[dependencies]
std = "builtin"
platform = { path = "../platform" }
```

依赖键是当前单元的 `use` 根，必须为合法的小驼峰标识符。允许与依赖自身包名不同。内建包只能来自当前发行版；显式导入也须声明依赖。预导入名字不受影响。路径依赖相对于声明清单解析，禁止绝对路径，目标必须含有效清单。只有 `kind = "library"` 的包可以作为上游依赖，依赖 `kind = "application"` 的包会在依赖图解析期报 `E1002` 拒绝。

生产源码使用 `[dependencies]`。同级 `tests/` 和 `benchmark/` 是独立的黑盒单元，分别使用 `[tests.dependencies]` 和 `[benchmark.dependencies]`，可导入自身、被测包的公开接口及本单元的直接依赖。它们不继承生产包的导入根，不会随生产包传递给消费者。`src/` 内白盒示例遵守生产包的导入规则。`zeno benchmark check <pkg>` 检查基准源码，无计时框架或自动运行约定。

例如，[`alloc/Zeno.toml`](../../lib/zeno/alloc/Zeno.toml) 的生产单元仅声明 `core`；黑盒测试声明 `core` 和 `std`；[`benchmark/vecAppend.zn`](../../lib/zeno/alloc/benchmark/vecAppend.zn) 使用基准单元声明的 `std` 来读时钟。三个目录共用这份清单：

| 命令 | 参与的单元 | 解析的根包依赖表 |
| --- | --- | --- |
| `zeno build lib/zeno/alloc` | 生产 | `dependencies` |
| `zeno test lib/zeno/alloc` | 生产、黑盒测试 | `dependencies`、`tests.dependencies` |
| `zeno benchmark check lib/zeno/alloc` | 生产、基准 | `dependencies`、`benchmark.dependencies` |

```toml
[workspace]
members = ["app", "platform", "tools/*"]
```

成员相对工作区根展开，规范化路径并按稳定顺序去重。每个成员保留自己的包身份。共享锁文件和输出目录，成员解析不自动授予跨包可见性。不允许重复身份、歧义来源和依赖环。循环诊断须标出路径上每个声明位置。

每个包（应用或库）的非代码静态资源固定放在包根目录 `res/` 下，按原始未压缩字节纳入（不压缩），统一按 `<pkgName>/<path>` 命名空间隔离。发布产物统一落在各自 `<pkgRoot>/build/out/<triple>/<profile>/`（库为 `<name>-<version>.zpkg`，应用为 `<name>[.exe]` 及 `external` 模式下的同级 `<name>.zres`），详见 [可发布编译包](COMPILED_PACKAGES.md) 与 [Manifest](MANIFEST.md)。

## 解析与复现

1. 校验清单。支持本地路径、工作区、内建与固定提交 `rev` 的 Git 依赖（`git` + `rev`，仅分支或标签无效）。`zeno fetch [dir]` 负责将 Git 依赖递归物化到内容寻址本地缓存（默认 `~/.zeno/git/<hash(url)[0..16]>/<rev>/`，可用 `ZENO_GIT_CACHE_DIR` 覆盖）并写出确定性 `Zeno.lock`；`check`/`build`/`test` 始终完全离线，未拉取的 Git 依赖或未接入的 Registry 依赖报 `E9002` 并禁止静默联网。脚手架可用 `zeno new <dir> [--bin|--lib]` 与 `zeno init [dir] [--bin|--lib]`。
2. 解析依赖图并验证目标能力。检查传递依赖使用的 `trust` 能力、根策略与包名单。已锁定的能力不能代替本次授权。拒绝无效来源、过期来源和权限提升。
3. `Zeno.lock` 存储格式 `version`、`root`、`compiler` 与按身份排序的 `[[package]]`。每个节点包含 `name`、`version`、`source`（如 `git:<url>#<rev>` 或 `path:<rel>`）、`manifestHash`、`contentHash`、`trust` 和从本地 `key` 到目标 `package` 的 `dependencies`。来源保存工作区相对路径、发行标识或固定的远程版本。禁止绝对机路径、临时目录、写入时间和凭证。
4. 普通解析产生确定性内容，仅在解析结果改变时原子更新。`--frozen` 模式下锁文件缺失、解析不符或本地缓存 Git 依赖的 `manifestHash`/`contentHash` 被篡改均报错，不改文件。可编辑工作区源文件的正常变化由增量系统独立跟踪，不能使每次函数编辑都要求更新锁文件。
5. 工具链、目标、能力、路径映射与依赖内容相同的构建应得到相同的公开摘要和可复现产物。生成代码和诊断使用逻辑包路径。细粒度缓存只读取与当前单元相关的解析投影，见 [编译模型](COMPILATION.md)。

## 兼容性

对外接口检查以提交的 `Zeno.api` 为基线，覆盖移除或收窄可见项、访问方式改变、扩大返回来源、强化前置条件、削弱返回保证、增加效果、可逸出类型变为视图、枚举成员变化、常量语义、布局和 ABI。只有函数体变化且所有公开承诺稳定时，普通调用方可复用。发布前 `Zeno.api` 必须与源码一致。实际内联、常量求值和泛型实例仍须检查其内容依赖。
