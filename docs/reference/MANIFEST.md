# Zeno.toml

包根清单使用 UTF-8 TOML。配置键区分大小写。未知字段、值类型错误、重复定义、缺失必需配置或不受支持的能力组合都要在生成代码之前报告。

```toml
[package]
name = "app"
version = "1.0.0"
kind = "application"

[dependencies]
std = "builtin"

[target]
triple = "x86_64-unknown-linux-gnu"
profile = "hosted"

[allocator]
default = true
symbol = "std.alloc.system"

[panic]
strategy = "abort"
stack = "symbols"

[oom]
strategy = "abort"

[trust]
ffi = false
rawMemory = false
hardware = false
inlineAsm = false
interrupts = false
threadSafety = false
dependencyTrust = false

[verify]
tier = 0
strict = false
auditTrust = false
allowTrustAssume = true

[resources]
mode = "embed"
include = ["**/*"]
exclude = []
```

## 包和目标

`[dependencies]`、`[tests.dependencies]`、`[benchmark.dependencies]` 支持相同的依赖来源和别名语法，分别控制生产、黑盒测试和基准源码的导入。目录、可见性与解析时机见[包管理](PACKAGE.md)。

- `package.name` 必填，使用合法的小驼峰标识符，例如 `name = "cryptoCore"`。`kind` 取 `application` 或 `library`，默认应用。只有应用可以指定 `entry`，默认为 `main.main`，对应 `src/main.zn` 中的 `main` 函数。`version` 对本地未发布包可省略。依赖、工作区与锁文件见 [包管理](PACKAGE.md)。
- 普通构建需要确定目标 `triple` 和 `profile`。库可以从消费方继承目标，独立宿主构建可默认本机。显式不受支持的目标须报错。`cpu` 和 `features` 影响代码生成与缓存键。目标能力配置与 Debug、Release 优化模式相互独立。

| profile | 能力 | 默认分配 | 失败处理 |
| --- | --- | --- | --- |
| hosted | 宿主系统、线程与标准库 | 开 | panic 和 OOM 默认为 abort |
| freestanding | 无宿主依赖 | 关 | 默认为 trap |
| kernel | 经授权的硬件能力 | 关 | 两项都要显式提供 handler |
| embedded | 受限资源和目标能力 | 关 | 两项都要显式提供 handler |

`allocator.default` 决定默认分配构造器是否可用。开启时须有可解析的 `allocator.symbol` 或目标内建提供者。`std.alloc.system` 表示宿主内建提供者。关闭时仍能使用显式分配器。配置本身不会触发初始化、链接线程池或分配内存。

## 失败路径

- `panic.strategy` 支持 `abort`、`trap`、`handler`。`unwind` 需要独立的展开和清理支持，未支持时报告 E9003，不能静默改为终止。`panic.stack` 取 `none`、`addresses` 或 `symbols`，符号化需要目标支持。仅在失败路径收集位置和堆栈。
- `oom.strategy` 支持 `abort`、`trap`、`handler` 或 `panic`。选择 `panic` 时分配失败计入可能 panic。可恢复分配 API 返回错误，不触发全局 OOM 策略。
- `handler` 在根包内按模块路径解析函数名，可写完整包名前缀。panic 处理函数签名是 `fun(info: core.panic.PanicInfo) -> Never`，OOM 处理函数签名是 `fun(layout: core.alloc.Layout) -> Never`。处理函数不能泛型化，也不能递归触发同一失败。显式终止不展开栈。
- `PanicInfo.stack()` 提供失败路径捕获的至多 32 帧。Hosted 目标支持地址；Darwin 和 Linux 的 `symbols` 还会查询宿主加载器可见的名称，无法解析时仍保留地址。非 Hosted 的自定义处理器不调用宿主栈采集器。`none` 不捕获和输出堆栈；OOM 的 Abort 诊断也遵循此设置。

## 授权

`trust` 默认关闭。`ffi`、`rawMemory`、`hardware`、`inlineAsm`、`interrupts`、`threadSafety` 分别授权外部调用、裸内存、硬件操作、内联汇编、中断入口和人工线程安全承诺。授权须同时满足目标能力、包策略和源码边界。

hosted 禁止 `hardware`、`inlineAsm` 和 `interrupts`。kernel 和 embedded 必须设 `requireReport = true`。报告按稳定顺序列出包、调用位置、能力和外部符号。`allowedPackages` 限定允许的包，`dependencyTrust` 控制第三方依赖能否使用授权。发行内建包能力由工具链清单校验，用户包不能冒充内建包。收紧授权后必须重新验证受影响的依赖、桥接和缓存项。

## 形式化验证策略（`[verify]`）

可选的 `[verify]` 表控制 `zeno verify` 的默认门禁等级，命令行显式参数优先级高于清单：

- `tier`：取整数 `0`、`1` 或 `2`（默认 `0`）。Tier 0 阻断 `refuted`，Tier 1 还阻断标为拒绝的硬义务上的 `unknown`，Tier 2 阻断报告内全部 `unknown` 与 `trust assume`。账本不匹配和禁止的假设在各级均导致失败。Tier 2 使用 Z3 时会检查部分证书规则，当前不保证独立重放或信任依赖完整。详见 [CLI 契约](CLI_CONTRACT.md#210-zeno-verify)。
- `auditTrust`：布尔值，默认输出 Trust Ledger 审计清单（默认 `false`）。
- `allowTrustAssume`：布尔值，为 `false` 时本次报告记录的任一 `trust assume` 都会导致验证失败（默认 `true`，Tier 2 下强制关闭）。
- `timeoutMs`：正整数，单个 SMT 义务求解超时毫秒数（默认 `3000`，可由 `ZENO_VERIFY_TIMEOUT_MS` 覆盖）。

## 资源打包配置（`[resources]`）

每个包（`application` 或 `library`）的非代码静态资源目录固定为包根目录下的 `res/`；只要 `res/` 存在即自动纳入，无需额外配置。可选的 `[resources]` 表仅用于按需调整载体模式与路径过滤：

- `mode`：最终应用资源载体，取 `"embed"`（默认，经纯 Zeno 最小 `res.o` 直出至只读数据段）或 `"external"`（旁路生成 `<name>.zres` 并运行时只读 `mmap`）。该字段由根 `application` 决定最终载体，库包仅提供自身 `res/` 内容；
- `include` / `exclude`：可选相对路径 glob 字符串数组（默认包含全部文件并自动忽略 `.DS_Store`、`._*`）。

所有资源文件均按原始字节原样存储（不做自动压缩；需要压缩的资源由开发者提前压缩后放入 `res/`），确保编译期零压缩开销、运行时 100% 零拷贝只读访问。多模块资源统一按 `<pkgName>/<posixRelPath>` 命名空间隔离，禁止隐式跨包覆盖；库包打成 `.zpkg` 时自动携带 `res/`，消费方应用编译与打包时自动合并全部依赖模块资源。
