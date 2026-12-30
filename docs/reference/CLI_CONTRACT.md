# Zeno CLI 与测试契约

本文定义 `zeno` 命令行接口、诊断流、退出码及规格测试协议，作为工具链与测试驱动的唯一边界。用户入口是独立 Zeno 应用 `packages/cli`；它在进程内复用 `compiler` 包的检查、构建、查询与编辑会话能力，并内置离线基准报告解析、配对 bootstrap 比较与基线提升模块（`cli.bench.*`）。`compiler` 包同时提供仅接受内部 `build` 命令的最小引擎入口，供自举链和 CLI 构建使用。

---

## 1. 退出码约定

| 退出码 | 含义 | 说明 |
| --- | --- | --- |
| `0` | 成功 | 检查、构建、测试或摘要比对全部通过 |
| `1` | 源码/清单/测试失败 | 语法、语义、借用、契约、清单、包依赖、`Zeno.api` 不一致或 `expect` 断言失败；`context` 目标不存在/歧义或 `preview` 拒绝编辑、候选检查失败、受影响示例失败 |
| `2` | CLI 用法错误 | 未知子命令、非法参数组合、缺失必需路径参数（含 `context` 缺少 `--hole/--at`、`preview` 缺少 `--edits`） |
| `3` | 编译器内部错误（ICE） | 验证器断言失败、外部工具异常崩溃等不可恢复故障 |

命令行参数必须是有效的 UTF-8。参数读取或解码失败时，`zeno` 在解析选项前向 `stderr` 输出文本诊断并返回 `2`。

---

## 2. 子命令与参数契约

### 2.1 `zeno check`

检查单个 `.zn` 文件（按隔离 hosted 模块检查，适配 `tests/spec/compile-*`）或一个 Zeno 包/工作区：

```sh
zeno check <file.zn | dir> [--manifest <Zeno.toml>] [--audit-trust] [--json]
zeno check <dir> --benchmark
```

- 传入 `.zn` 文件时：将其视为单文件隔离模块（默认 hosted，自动挂接内建 `core`/`runtime`/`alloc`/`std`），不要求目录内存在 `Zeno.toml`。
- 传入目录或 `--manifest` 时：按 [MANIFEST.md](MANIFEST.md) 与 [PACKAGE.md](PACKAGE.md) 加载包图，并在存在 `Zeno.api` 时执行一致性比对（不一致报 `E0312`）。
- `--audit-trust` 在检查通过后输出该包的 Trust Ledger（汇总所有 `trust block`、`trust extern` 与 `trust assume`）。
- `--benchmark` 递归检查包内 `benchmark/**/*.zn` 和生产源码，不加载 `tests/`，不执行用户代码。基准模块使用 `[benchmark.dependencies]`，无需入口函数。

`zeno check <单文件或包> --fix [--diff] [--write] [-o <新文件>]` 对顶层函数中解析器标出的语句分隔分号提出换行替换，并在无语法阻塞时收集前端诊断中的 `machine_applicable` 编辑（如唯一可见公开声明的缺失 `use` 导入）。包模式只修复根包生产源码，将所有编辑一起放入覆盖层，运行正式语义检查并复核输入清单及内容。默认输出输入与原文指纹及 UTF-8 字节编辑；`--diff` 输出标准 unified diff；`--write` 在语义复核与输入指纹复核全部通过后原子写回源文件；`-o <新.zn|.json>` 发布新文件（与 `--write` 互斥）。其他语法错误、候选类型错误、测试内编辑或复核时输入变化，均整组拒绝。

### 2.2 `zeno build`

编译为目标产物或中间表示：

```sh
zeno build <file.zn | dir> [--manifest <Zeno.toml>] [--debug | --release] [-g | --debug-info] \
  [-O0|-O1|-O2|-O3|-Os|-Oz] [-flto|-flto=thin|-fno-lto] \
  [--emit llvm-ir|ir-manifest|obj|bc|bin|c-header] [--c-header <path>] \
  [--ir-manifest <manifest-path>] [-o <output-path>] \
  [--linker auto|mold|wild|lld|default] [--link-arg <arg>] [--frozen] [--json]
```

- `-g` / `--debug-info` 启用确定性 DWARF 调试信息（`LineTablesOnly`：`!DICompileUnit`、`!DIFile` 使用逻辑相对路径与 `directory: "."`、`!DISubprogram`、`!DILocation`），并纳入构建/包产物缓存键，保持双不动点确定性；运行时另支持环境变量 `ZENO_BACKTRACE=1`（按需开启符号化栈帧，默认行为不变）与 `ZENO_BACKTRACE=0`（抑制栈帧）。
- `--emit c-header` / `--c-header <path>` 为包内全部 `@Export` + `@Abi(C)` / `@Abi(BridgeC)` 导出函数生成确定性 C99 头文件（含 header guard、`<stdbool.h>`/`<stddef.h>`/`<stdint.h>`、`ZenoOption_*`/`ZenoResult_*` 输出结构 `typedef` 与按导出符号字典序排列的函数原型）。

编译配置（编译器 `CompileConfig`，CLI 与内部引擎共用同一解析实现）：

| 选项 | 字段 | 语义 |
| --- | --- | --- |
| `-O0`（默认） | `optimization = O0` | 最低延迟代码生成，适合开发迭代 |
| `-O1` / `-O2` / `-O3` | `optimization = O1/O2/O3` | 直接映射到 clang 优化级别 |
| `-Os` / `-Oz` | `optimization = Os/Oz` | 优化体积（`Oz` 更激进） |
| `-flto` / `-flto=thin` | `lto = Thin` | 在全部支持目标（macOS/Linux/Windows）启用 ThinLTO（Linux/Windows 自动选用 `lld`），链接时使用 `libzeno-runtime.bc` |
| `-fno-lto`（默认） | `lto = Off` | 关闭 LTO，链接 `libzeno-runtime.a` |
| `--debug`（默认） | 预设 `profile = Debug` 与 `compile = { O0, Off }` | 选择 Debug 布局/输出目录（`<pkg>/build/debug/`）与低延迟优化预设 |
| `--release` | 预设 `profile = Release` 与 `compile = { O3, Thin }` | 同时选择 Release 布局/输出目录（`<pkg>/build/release/`）与优化预设 |

- 同一字段重复出现时后者覆盖前者；`--debug` 与 `--release` 在 `build`/`test` 中互斥；显式 `-O*`/LTO 选项优先于 `--debug`/`--release` 预设且与出现顺序无关：`--release -O2` 与 `-O2 --release` 都表示 Release 布局 + `-O2` + ThinLTO，`--release -fno-lto` 表示 Release 布局 + `-O3` 且无 LTO；仅写 `-O2` 不会改变默认输出目录或 Release 布局，仍走 Debug 布局但以 `-O2` 生成代码；
- `CompileConfig` 当前只负责优化级别与 LTO；目标 triple、运行环境 profile、panic/OOM 策略与栈展开等仍由 `Zeno.toml` 目标/策略配置决定，新增编译配置应统一加入 `CompileConfig` 并同步纳入后端参数与缓存键；
- `CompileConfig`、后端编译/链接参数、运行时 `.bc` 选择、快照与包产物缓存键（`O0+off`、`O2+thin`、`O3+thin` 等）始终由编译配置派生，切换优化级别或 LTO 模式不会复用错误的缓存对象；
- `--emit obj` 输出原生目标文件并忽略 ThinLTO（使用所选优化级别）；`--emit bc` 输出 ThinLTO 兼容的 LLVM Bitcode；
- 优化/LTO 选项仅适用于 `build` 与 `test`；`test` 固定关闭 LTO，但保留所选优化级别。

- 默认 `--emit bin`（生成可执行文件或库产物）；
- `--emit llvm-ir` 输出确定性文本 `.ll`（Debug 双不动点门禁直接比对 `.ll` 的 SHA-256）；
- `--emit ir-manifest` / `--ir-manifest <path>` 走与 `--emit bin` 相同的多单元与独立包流水线，流式计算全部上游包及根包 CGU 的纯 LLVM IR 256 位摘要并输出无路径依赖的 `zeno-ir-manifest 1` 清单（`--emit ir-manifest` 不调用 `clang` 或链接器，供 Release ThinLTO 跨代跨并发多单元不动点门禁使用）；
- `--emit obj` 输出原生目标文件（`-O0` / Release `-O3`，不带 ThinLTO，适配静态归档 `libzeno-runtime.a` 与 C FFI）；`--emit bc` 输出 ThinLTO LLVM Bitcode（`.bc`，用于运行时 `libzeno-runtime.bc` 等跨包内联产物）；
- Debug 使用 LLVM 低延迟配置（`-O0`）并严格链接 `libzeno-runtime.a`；全部宿主目标（macOS/Linux/Windows）的 `--release` 统一使用 `-O3` + 全平台并行 ThinLTO（`-flto=thin`）：Linux/Windows 自动选用 `lld`、macOS 优先探测并使用 `ld64.lld`（缺失或 `--linker default` 时回退 Apple `ld`），按 `--jobs`（默认 `all`）显式传递并行 ThinLTO 与链接线程参数（ELF/Mach-O/MinGW `lld` 使用 `--thinlto-jobs` + `--threads`，MSVC `lld-link` 使用 `/opt:lldltojobs` + `/threads`）、链接期 ThinLTO 增量缓存（`<buildRoot>/thinlto-cache` 与 2 GiB/336h 淘汰策略，配合稳定相对对象路径 `obj0.o..objN-1.o` 避免临时目录名破坏缓存键）、可重现链接标志（macOS `-Wl,-reproducible` / Linux `-Wl,--build-id=none` / Windows GNU `-Wl,--no-insert-timestamp` / Windows MSVC `-Wl,/Brepro`）并严格链接 `libzeno-runtime.bc` 以跨包内联消除 `std -> runtime` 薄 C ABI 包装层，不做静默降级（缺失对应运行时产物时直接以 `E0902` 失败）；种子与源码树模式的运行时目录由环境变量 `ZENO_RUNTIME_DIR` 指定（未设置时自动按 `zeno` 同级目录、`../lib`、`build/{bootstrap,release,debug}`、`out/{bootstrap,release,debug}` 探测）；
- 安装版从可执行文件定位 `toolchain.toml`，只使用所选 `targets/<triple>/runtime/`；不跨目标搜索宿主运行时。常规 `build` 与 `check` 可直接读取 `targets/<triple>/packages/`，`--cache-dir` 只改变可写缓存位置。`ZENO_STDLIB_FROM_SOURCE=1` 禁用已安装的标准包以验证源码构建；配合新建的空缓存可测量完全冷编译。若输入项目位于包含 `lib/zeno` 的源码工作区，则优先使用工作区的标准库源码并从源码编译标准包，不复用 SDK 的 `sources/stdlib` 或已安装包；自举 Stage 0 会脱离 SDK 目录运行种子编译器，以编译当前仓库源码并支持 `ZENO_RUNTIME_DIR` 回退。
- 编译器可通过环境变量 `ZENO_LLVM_CLANG` 指定 `clang` 路径（macOS 默认自动探测 Homebrew LLVM 23）；链接器通过 `--linker auto|mold|wild|lld|default`（或 `ZENO_LINKER`）与 `--link-arg <arg>` 控制（Linux/Windows ThinLTO 自动保证使用 `lld`）。
- **零开关极速默认路径**：`check`/`build`/`test`/`api`/`outline`/`search`/`callers`/`impls`/`context`/`preview`/`diff` 始终透明接入统一单实例多工作区常驻服务 `zeno-daemon`（按 `(compilerDigest, toolchainEnv)` 全局共享、有界 LRU 多工作区缓存池、1024 MiB 默认内存预算、空闲 `60s` 自动收缩冷工作区、`300s` 自动退出、POSIX `kill(pid, 0)` 0ms 僵死锁清理与崩溃自动单次重试），所有查询命令均在 daemon 进程内直接复用常驻文件/模块摘要及 L2 查询池；Debug 构建在 `zeno-daemon` 进程内经 `Condvar` 零二次 IPC 直调 `libLLVM-23` 多线程编译 CGU，并默认启用多态泛型代码共享（`polyGeneric`）与多包动态库拆分缓存（单文件与 `--release` 自动静态链接）；`zeno test` 在 Debug 宿主环境下默认由 `zeno-daemon` 按需托管单线程 fork 隔离 MCJIT 子进程执行（退出时自动回收，缺失 `zeno-daemon` 或 `--release`/Windows 时自动回退测试二进制）；`--release` 始终执行全单态化用户泛型 + `-O3` + ThinLTO。

### 2.3 `zeno test`

编译并执行 `example` 块中的 `expect` 断言与 `std.test` 富断言：

```sh
zeno test <file.zn | dir> [--manifest <Zeno.toml>] [--filter <pattern>] [--exact] [--list] \
  [--report-json <path>] [--json]
```

- 按[测试范围](TESTING.md#标准库日常改动按行为选测)使用 `--filter` / `--exact` 筛选用例。
- 传入单文件 `.zn` 时：执行该文件内的所有 `example` 块。
- 传入包目录（或 `--manifest`）时：自动加载目标包 `src/` 中的 `example`（白盒单元测试），并递归发现与 `src/` 同级的 `tests/**/*.zn`（按独立黑盒测试包 `tests` 加载，仅可访问目标包 `pub` 接口，同目录内测试文件可通过 `use tests.<mod>` 复用辅助模块；`src/` 不能反向导入 `tests`）。不执行依赖包或无关内建包的 `example`。
- 测试 harness 在宿主上执行；被测源码保留生产包的导入边界。黑盒测试使用 `[tests.dependencies]` 声明自己的依赖，例如导入 `std.test` 时声明 `std = "builtin"`（测试 `std` 包自身时除外）。
- `--filter <pattern>` 按 `<modulePath>.<exampleName>` 子串过滤待执行的测试；`--exact` 改为匹配完整测试名。指定过滤器但零个测试匹配时报告诊断并以退出码 `1` 失败。测试顺序固定按 `(modulePath, exampleName)` 字典序。
- `--list` 只运行到测试发现阶段，按稳定顺序每行输出一个完整测试名；不生成 LLVM IR、不调用 clang/链接器，退出码 `0`。
- 测试 harness 是独立构建产物：缓存在 `<buildRoot>/test/<package>.harness[.exe]`，并配套记录顺序测试清单 `<harness>.tests`。快照回执覆盖清单、锁文件、`src/`、`tests/`、内建 `std.test`、编译器/工具链/运行时身份以及 `--filter`/`--exact` 选择。快照未变且 harness 校验通过时，直接执行缓存二进制（零解析/检查/代码生成/链接任务）；源码或选择变化时重新构建 harness。
- 每个测试开始/结束时向 stderr 写入保留事件标记 `__ZENO_TEST_BEGIN__:<fnId>:<fullName>` 与 `__ZENO_TEST_END__:<fnId>`。原生 harness 路径在测试用例数 `>= 8` 且未传 `--jobs 1` 时，自动按 `--jobs`（默认最多 4 分片、每分片至少 4 个用例、上限 8 分片）将 `[0, N)` 切分为独立进程并发执行，并按原始字典序汇总确定性结果报告；传 `--jobs 1` 强制单进程顺序执行。任一分片内发生 `expect` 失败、普通 panic 或终止信号导致进程中止时，驱动依据最后启动的测试精确定位失败项并记录消息、位置与终止原因，然后通过内部参数 `--zeno-test-start=<n>`/`--zeno-test-end=<n>` 续跑该分片剩余测试（不依赖栈展开或每测一进程），保证全部失败都被报告且不跳过后续测试。单文件 `.zn` harness 按输入路径摘要隔离文件名，避免并发执行时冲突。区间选择由 `std.test` 的 `pkg` 级辅助直接读取进程 argv，零分配且不引入宿主环境/String 依赖。
- 默认文本模式输出简洁测试报告：`running N tests`、逐条 `test <fullName> ... ok|FAILED`、失败详情块（测试声明位置、panic 首行、源码位置、信号/退出码、`replay: zeno test <pkg> --exact <fullName>`）与 `test result: ... X passed; Y failed; Z skipped in Nms` 汇总；诊断仍输出到 stderr。`--json` 在全部通过时保持 stdout 为空，失败时按诊断协议输出 JSON Lines（含失败消息与详情 note），文本报告不写入 stdout。
- `--report-json <path>` 原子写出稳定的机器报告（`schemaVersion: 1`）：`package`、`status`（`ok`/`failed`）、`summary`（`total`/`passed`/`failed`/`skipped`/`durationMs`）以及按发现顺序排序的 `tests[]`（`name`/`module`/`file`/`line`/`status`，失败项附 `failure`：`kind`（`assertion`/`panic`/`signal`）、`message`、`detail`）。报告文件与 `--json` 的诊断流互不污染；`durationMs` 是报告中唯一随运行变化的字段。
- 任一测试失败返回退出码 `1`；用法错误返回 `2`；内部错误返回 `3`。`std.test` 断言快速路径不分配内存，仅在失败路径通过 `Debug` 格式化值。

### 2.4 `zeno benchmark`

构建并运行包的 `benchmark/` 基准单元（基于一等 `benchmark name(mut b: Bencher) { ... }` 与内建 `std.bench`）或独立 benchmark 应用，以及离线比较/提升运行报告：

```sh
zeno benchmark <pkg>... [--list] [--filter <pattern>] [--exact] [--quick] \
  [--samples <N>] [--replicates <N>] [--warmup-ms <N>] [--target-ms <N>] [--save <dir>] [--json] \
  [--jobs <N>] [--build-only] [--debug|--release] [-O0|-O1|-O2|-O3|-Os|-Oz] \
  [-flto=thin|-fno-lto] [--out <path>] [-- <runner args>]
zeno benchmark compare <baseline-dir> <candidate-dir> [--json] \
  [--gate never|regression|non-equivalent|strict] [--threshold <ratio>] [--band <ratio>] \
  [--confidence <level>] [--bootstrap <count>] [--min-replicates <count>] [--seed <u64>] \
  [--allow-machine] [--allow-os] [--allow-toolchain] [--allow-target] \
  [--allow-optimize] [--allow-lto] [--allow-runtime-variant] [--allow-allocator]
zeno benchmark promote <run-dir> <baseline-dir> [--force]
```

- `<pkg>...` 默认以 Release（`-O3` + ThinLTO）构建：当包存在 `benchmark/` 目录时自动走 `build-benchmark` 并由编译器合成基准 harness（无需 `main.zn` 与外部 `packages/bench` 依赖，常规 `build`/`check`/`test` 不加载 `benchmark/`）；无 `benchmark/` 目录时兼容构建独立 `application` 基准包。`--debug` 切换为 `-O0` + 关闭 LTO；可用 `-O*` 与 `-flto=thin`/`-fno-lto` 覆盖优化选项，`--jobs <N>` 控制编译并发度。传入多个包路径时自动采用**并行编译 + 严格串行采样**流水线（多包模式不接受 `--out`）。`--build-only` 仅构建并输出可执行文件路径。
- 常用运行参数（`--list`、`--filter`、`--exact`、`--quick`、`--samples`、`--replicates`、`--warmup-ms`、`--target-ms`、`--save`/`--output-dir`、`--json`）可直接传递无需 `--`；终端直接输出对齐的中位数、MAD 与吞吐表，`--save <dir>` 写出 `zeno.bench.report/1` 目录供 `compare` / `promote` 离线分析（未显式指定 `--replicates` 时，`--save` 自动采集 3 轮独立 replicate 以满足 `compare` 配对统计要求）；`--` 后的额外参数仍原样透传给底层 runner。
- 驱动将实际编译配置通过 `ZENO_BENCH_OPTIMIZE`（如 `O2`、`Oz`）与 `ZENO_BENCH_LTO`（`off`/`thin`）传给 runner，用于 `run.json` 的构建元数据与跨配置比较。
- `compare` 读取两个 run 目录，默认以 `regression` 门禁判定：失败返回 `1`，输入/格式/环境错误返回 `2`，否则返回 `0`。机器可读 JSON 包含比较方法版本、策略参数、每用例的 `verdict`、配对 replicate 数、几何均值比值与 bootstrap 区间，以及门禁计数。
- `promote` 只接受完整且校验通过的 run；目标基线已存在时必须显式 `--force`，否则拒绝覆盖。

### 2.5 `zeno new`、`zeno init`、`zeno fetch` 与内部校验命令

```sh
zeno new <dir> [--bin | --lib] [--json]
zeno init [dir] [--bin | --lib] [--json]
zeno fetch [dir] [--frozen] [--json]
zeno manifest-check <path/to/Manifest.toml> [--json]
zeno package-check <package-root-dir> [--frozen] [--json]
```

- `new <dir>` 创建新包目录、`Zeno.toml`、`src/main.zn`（或 `--lib` 的 `src/lib.zn`）与 `.gitignore`；`init [dir]` 在已有目录初始化脚手架（若已存在 `Zeno.toml` 则拒绝覆盖）。
- `fetch [dir]` 递归拉取清单中带固定提交 `rev` 的 Git 依赖到内容寻址本地缓存（默认 `~/.zeno/cache/v1/git/<hash(url)[0..16]>/<rev>/`，可通过 `ZENO_GIT_CACHE_DIR` 覆盖），剔除 `.git` 元数据后原子写入确定性 `Zeno.lock` 并立即校验传递 `[trust]` 与内容哈希。`check`/`build`/`test` 始终完全离线，支持 `--frozen` 强制校验锁文件与缓存内容哈希；未执行 `zeno fetch` 的 Git 依赖报 `E9002` 并提示运行 `zeno fetch`。
- `clean [path] [--deps] [--global|--cache] [--all] [--cache-dir <dir>] [--json]` 清理当前模块 `<pkg>/build/`（含 `debug/`、`release/`、`out/`、`test/` 输出与本地构建缓存）；`--deps` 同时清理本地路径依赖的 `<dep>/build/`；`--global`/`--cache` 清理全局 `~/.zeno/cache/v1/` 及历史 pre-v1 残留目录；`--all` 一次性清理全部。
- `package [path] [--target <triple>] [--debug] [--release] [-o <out>] [--force] [--verify|--no-verify] [--dry-run] [--jobs <N>] [--json]` 原生发布可搬迁、无源码的 `.zpkg` 编译包闭包（零 Python 依赖）。路径可省略默认当前包根目录；默认使用当前 SDK/宿主目标，未指定 `--debug`/`--release` 时同时产出 `<pkgRoot>/build/out/<target-triple>/{debug,release}/<name>-<version>.zpkg`（缺省 `version` 默认 `"0.0.0"`）；`-o <dest.zpkg>` 产出单个合并 `.zpkg`，`-o <dir>` 按 `<dir>/<target>/<profile>/` 分层输出；默认拒绝覆盖已有输出（需 `--force`）并启用全新缓存消费方自验（`--no-verify` 可跳过）。详见 [可发布编译包](COMPILED_PACKAGES.md)。
- `manifest-check`、`package-check`、`layout-check`、`incremental-check` 为内部规格测试子命令（已从用户 `--help` 隐藏，仅供 `run_spec_tests.py` 调用）；
- `manifest-check` 仅校验单个 TOML 清单的语法、字段、目标能力与授权策略，不读取源码；
- `package-check` 校验清单、本地依赖图、`Zeno.lock` 一致性与传递授权（未获取的远程 Git 或未实现的 Registry 依赖报 `E9002`）。

### 2.6 `zeno api`

```sh
zeno api [--update | --check] [--manifest <Zeno.toml>] [--json]
```

- `--update`：按确定性字典序重新生成 `Zeno.api`；
- `--check`（默认）：与已提交 `Zeno.api` 比对，有差异时以 `E0312` 退出码 `1` 失败。

### 2.7 `zeno context`

在指定源码位置查询“这里允许写什么”：

```sh
zeno context <file.zn | dir> --hole <name> [--compact] [--expand <ref>] [--json]
zeno context <file.zn | dir> --at <file>:<line>:<col>|<file>:<byte> [--compact] [--expand <ref>] [--json]
zeno context <file.zn | dir> --function <name> [--compact] [--expand <ref>] [--json]
zeno context <file.zn | dir> --hole <name> --max-candidates <N> --json
zeno context <file.zn | dir> --hole <name> --overlay <path>=<draft-file> --json
```

- `--hole` 按名字定位命名占位符；同名多处返回 `queryStatus: "ambiguous"` 及 `matches`（符号与范围）供消歧，退出码 `1`。需要唯一消歧时改用 `--at`。
- `--at` 的 `<file>` 是与包内模块路径后缀匹配的源码路径，支持 1-based `<file>:<line>:<col>` 行列坐标与 0-based `<file>:<byte>` UTF-8 字节偏移；选择包含该位置的最内层表达式，空白或越界处返回 `queryStatus: "noExpression"`，退出码 `1`。目标不存在返回 `noTarget`。返回的 `target` 同时包含 `startByte`/`endByte` 与 `startLine`/`startColumn`/`endLine`/`endColumn`；`available[]` 对后续仍有引用的局部绑定附带 `usedLater: true` 与 `laterUseLines[]`。
- `--compact` 返回高信噪比紧凑首屏，用稳定快照引用（`why/F<n>`、`setup/T<n>`、`decl/D<n>`、`alt/C<n>`）折叠大段依据与测试前置代码；`--expand <ref>` 在同一快照上按需展开单条引用详情（`tool: "zeno-context-expand"`）。
- `--function <name>` 按简单名或限定名定位自由函数及 `Type.method` 方法（如 `labelView` 或 `Vec.tryPush`；同名多处返回 `ambiguous`），返回该函数的返回类型（保留函数与所属 `impl` 的真实泛型参数名，如 `Vec<T, A>`、`Result<Unit, (AllocError, T)>`）、参数权限、显式约束/效果、返回来源与按 `defId`/单态化反向调用边到达的示例，`target.kind` 为 `"function"`；查询函数时同时展开包级 `tests/**` 黑盒示例，对带 `tests/**` 的 `freestanding` 库包按 hosted profile 检查测试包（与 `zeno test` 一致），方法无直接调用边到达时保守回退到包级示例并在 `unknowns` 说明。
- `--max-candidates <N>` 限制候选数量（默认 `8`，允许 `1..256`）；预算不足时 `coverage.search` 为 `"truncated"` 并在 `unknowns` 说明，核心上下文（期望类型、可用变量、事实、硬约束、返回来源）不受影响。
- `--overlay <path>=<draft-file>` 用只读内存草稿替换一个源文件，优先于磁盘内容；可用于编辑器中尚未保存的修改。查询以只读方式复用摘要/查询缓存及上游包产物，草稿不发布摘要缓存、不修改源文件或 `Zeno.api`。
- `--json` 输出单行协议对象，含 `schemaVersion`、`tool`、`queryStatus`、`sourceStatus`（`complete`/`incomplete`/`invalid`）、`snapshotId`、`target`、`symbol`、`expected`/`expectedReason`/`actual`、`available`（含权限与 `reason`）、`facts`/`factTexts`（每条含 `kind`、`reason` 与来源位置）、`lostFacts`（失效事实、失效原因与失效位置）、`constraints`/`effects`/`derivedEffects`/`returnSources`、`evidence`、`examples`（按解析后的 `defId` 反向调用图线性裁剪到确实到达目标或其单态实例的示例）、`behavior`（逐条列出相关示例的断言条件——覆盖顶层与 `match`/`if`/`for`/`while` 嵌套块中的 `expect` 及 `std.test` 的 `assertEq`/`assertNe`/`assertTrue`/`assertFalse`/`assertApproxEq`/`fail`——以及按目标、接收者与匹配绑定裁剪后的构造输入 `setup`、依赖函数、源码位置、`line` 与 `status: "not_run"`；函数查询同样按目标裁剪相关断言与构造输入，`--function` 同名歧义返回 `queryStatus: "ambiguous"` 与 `matches`；查询不执行项目代码，未运行与未证明不会标成通过，缺少断言时在 `unknowns` 说明）、`behaviorLimits`（证据边界提示，例如示例中同一接收者重复 `.clone()` 时提示增加两个独立资源才能区分返回句柄身份）、`candidates`/`alternatives`（后者含 `expression`、`status`、`source`、`requires`、`effects`、`imports`、`calls` 声明摘要）、`coverage`、`unknowns`、`diagnostics`。候选由目标类型、返回来源、可用值与事实按正式类型合一和前置条件推导，不依赖方法名特例。`snapshotId` 由 `check`、`context`、`preview` 共用的快照入口计算，覆盖生产源码、`tests/**` 内容与 `Zeno.api`（预检还纳入候选内存覆盖层），与 `ZENO_STATS_JSON` 中的 `snapshot_id` 字段一致。正常源程序取得上下文退出码为 `0`；合法草稿但含 `hole` 时 `sourceStatus` 为 `incomplete` 且仍返回 `0`，正常 `check` 仍报 `E0311`。
- 退出码：成功或合法草稿取得上下文 `0`；目标不存在/歧义/无表达式、解析失败等 `1`；选项用法错误 `2`；内部错误 `3`。

`--function` 与 `--at` 的 JSON 结果还提供 `declarations`：参数、返回类型与泛型约束引用的具名类型（含枚举分支），以及实际调用的函数或方法签名。位置查询按调用位置过滤。每项带实例身份、限定名、文件和字节范围，可据此展开源码；不会递归列出整个接收者的方法表。

#### 可选的编辑器会话

编辑器也可用专用子进程 `zeno editor-session <path> [--cache-dir <dir>] [--jobs N]` 对同一输入连续执行检查和查询。标准输入和标准输出均使用 UTF-8 JSON 行；客户端一次提交一个请求，收到结束事件后再发下一次。标准错误只用于工具错误。

请求示例：`{"version":1,"method":"check"}`、`{"version":1,"method":"context","function":"main"}`。查询使用 `function`、`at`、`hole` 之一。可同时提供 `path` 和 `text` 指定本次请求的单文件未保存内容。每次均重新发现磁盘输入，只复用通过源码指纹复核的文件摘要；未保存文本和查询结果不进入已保存输入的快照。

每个请求输出与对应 CLI 相同的 JSON 诊断或语义查询记录，再输出 `{"event":"done","version":1,"status":0}`。版本为正整数；同一版本可做多个查询，过期版本返回状态 2，版本跳跃丢弃进程内摘要。客户端应忽略已过期的响应；需立即取消时可终止该专用子进程。分支、工具链或工作区切换可重新启动连接。EOF、60 秒无请求或处理完 512 个请求后退出；单帧上限为 1 MiB，超限关闭连接。仅保留一组受大小及数量约束的文件摘要。

### 2.8 `zeno preview`

在隔离快照中预检一组补丁“会影响到谁”，默认不运行项目代码：

```sh
zeno preview <pkg-dir> --edits <edits.json> [--json] [--run-affected]
```

- `edits.json` 结构为 `{"baseSnapshotId":"<snapshotId>","edits":[{"path":"<workspace-relative>","startByte":0,"endByte":1,"replacement":"..."}]}`。所有区间均相对同一原始基线版本（UTF-8 字节半开区间）；拒绝过期 `baseSnapshotId`、越界、重叠编辑和落在多字节 UTF-8 字符内部的边界，返回 `status: "rejected"` 与退出码 `1`。
- 单条编辑可附 `sourceFingerprint`（如 `check --fix` 生成的原文指纹）。任一文件与所附指纹不符即整组拒绝，即使原区间仍在界内。
- 校验全部通过才一次性生成候选快照；预检不覆写源文件、`Zeno.api`、已验证构建记录或正式缓存。候选解析/语义检查错误或公开摘要与 `Zeno.api` 不一致时 `status: "failed"`、退出码 `1`，并在 `checks.publicApi` 中标记 `E0312` 失败项。
- JSON 输出含 `schemaVersion`、`tool`、`status`（`ok`/`failed`/`rejected`）、`ok`、`baseSnapshotId`、`candidateSnapshotId`、`changedModules`、`apiChanges`（`symbol`/`change`/`fields`/`before`/`after`）、`affected`（`symbol`/`reason`/`file`/`startByte`/`endByte`，仅当前快照可见调用方）、`checks`（`base`/`candidate`/`publicApi`/`tests`/`behavior`/`differential`/`contracts`）、`tests`（`name`/`module`/`file`/`startByte`/`endByte`/`reason`/`status`/`failureKind`/`detail`）、`behavior`（基线断言保护：`ok`、`executed`、`checked`/`preserved`、`removed`/`changed`/`added`/`setupChanges`/`dependencyChanges`/`examplesRemoved`/`examplesAdded`、失败 `failures`（含 `example`/`kind`/`detail`/`assertion`/`assertions`/`failedLine`/`replay` 与位置；`expect failed at line N` 会定位到对应基线断言）、`staticFailures`（候选静态安全/契约诊断）、`evidenceLimits`（证据边界提示）、`unknowns` 与 `differential`（`executed`/`ok`/`checked`/`inputsChecked`/`probes`，`differences` 含 `function`/`input`/`before`/`after`/`kind`（`value_changed`/`candidate_panic`）/`detail`，以及输入域与证据边界 `boundaries`））、`contractCompatibility`（公开契约的语义兼容性检查结果，含 `symbol`/`kind`（`requires_strengthened`/`requires_weakened`/`ensures_weakened`/`ensures_strengthened`）/`before`/`after`/`blocking`）、`unknowns` 与 `diagnostics`。输出稳定去重排序，不含临时绝对路径、时钟或遍历次序。
- 行为基线独立保护：对比基线与候选的示例断言（含顶层与嵌套控制流内的 `expect` 及 `std.test` 断言）、`setup` 与示例依赖函数（按解析后的语义调用图跨模块收集，含断言内部嵌套调用且排除直接断言目标函数）；删除或改写原断言、缩小输入构造、修改或移除示例依赖、删除示例均使 `behavior.ok=false` 与预检 `status: "failed"`。默认 `tests[].status` 为 `not_run`；加 `--run-affected` 时在隔离临时工作区（`out/preview-tmp/<candidateSnapshotId>`，运行后清理）通过单次 `zeno test --report-json` 复用单一测试 harness 执行受影响示例，并在运行前把候选模块中被改写或删除的基线示例块及其基线依赖函数（包括跨模块依赖所在模块）恢复为基线版本，因此候选改写验收条件或辅助函数不能掩盖回归。失败按 `failureKind` 区分 `behavior`（`expect failed` / `assertion failed` 业务差异）与 `safety`（panic/前置条件等安全失败），附 `detail` 与可重放的 `replay` 示例过滤命令。预检对基线与候选以只读方式复用摘要缓存与未受覆盖的上游包产物，对带 `tests/**` 的 `freestanding` 包按 hosted profile 检查，不写正式缓存。任一受影响示例失败、基线断言保护失败、差分发现候选与基线在生成输入上结果不同（`behavior.differential`）或阻断性契约不兼容（加强前置条件、削弱后置保证）使预检 `status: "failed"`、退出码 `1`；差分探针只覆盖变更的无契约 `@Pure` 函数（基本/Text 参数至多 2 个、无同模块辅助依赖），未发现差异不代表等价；兼容的契约变化（削弱前置、加强后置）可见但不阻断。包级 `tests/**` 中的示例断言同样纳入基线保护与受保护执行。无法创建临时工作区或启动测试时保留 `not_run` 并说明原因。
- 退出码：预检通过（含 `--run-affected` 全部通过）`0`；拒绝编辑、候选检查失败、公开摘要不一致或受影响示例失败 `1`；用法错误 `2`；内部错误 `3`。

`zeno preview <当前包目录> --against <基线包目录或Git提交> [--task-base <任务起始目录或Git提交>] [--json] [--run-affected]` 与 `--edits` 互斥。Git 版本先解析为提交，再在临时目录中读取相同相对路径的基线包；目录形式适合保存任务开始时的快照。两边分别解析和检查，新增、删除及未跟踪的源码均按模块内容比较。原始断言保护、语义 API 比较与受影响示例沿用编辑预检。

额外的 `workspace` 对象列出模块增删、清单／锁／公开摘要文件变化、信任授权的改变，以及两侧发生变化且含有 `trust` 或 `extern` 的模块（提示人工复核，不等同于证明权限已扩大）。`testSelection: "none_found"` 表示没找到关联测试。无法判定完整兼容性时返回 `compatibility: "unknown"`。仅提供两份快照时 `attribution: "unknown"`；同时提供 `--task-base` 时返回三方归因 `attribution: "task_separated"`，并附 `taskBaseSnapshotId`、`taskChangedModules`、`preExistingChangedModules` 与 `mixedChangedModules`。

### 2.9 `zeno stats`、`zeno cache`、`zeno clean` 与内建编译遥测

每次执行 `build`/`check`/`api`/`test` 时，编译器都会原生采集分阶段纳秒耗时与增量复用计数器，并按缓存域自动落盘：`build` 写入 `<buildRoot>/stats/build-last.{json,txt}`（默认 `<root>/build/stats/`），`check`/`api`/`test` 写入 `<queryRoot>/stats/query-last.{json,txt}`（默认全局 `~/.zeno/cache/v1/stats/`）：

```sh
zeno stats [path] [--scope build|query] [--cache-dir <dir>] [--json]
zeno cache status [path] [--scope all|build|query] [--cache-dir <dir>] [--json]
zeno cache prune [path] [--scope all|build|query] [--max-mb <N>] [--cache-dir <dir>] [--json]
zeno clean [path] [--deps] [--global|--cache] [--all] [--cache-dir <dir>] [--json]
```

- 任意编译命令均可附加 `--timings`（向 `stderr` 输出分阶段耗时、单行 `zeno stats <json>` 与人类可读编译统计表）或 `--explain-rebuild`；脚本/CI 可通过环境变量 `ZENO_STATS_JSON=<path>` 原子写出完整 `schema_version: 1` JSON；均不污染 `--json` 的 `stdout` 诊断流。
- 关键指标涵盖 `files_discovered`、`files_parsed`、`files_summary_reused`、`modules_resolved`、`modules_summary_reused`、`declarations_rebuilt`、`declarations_reused`、`functions_checked`、`functions_reused`、`functions_materialized`（与语义检查数严格区分）、`instances_created`、`instances_reused`、`queries_loaded`、`queries_validated`、`cache_bytes_read`、`cache_bytes_written`、`cache_shards_read`、`cache_shards_written`、`cache_chunks_reused`、`package_summaries_reused`、`packages_compiled`、`packages_reused`、`package_objects_compiled`、`package_objects_reused`、`objects_compiled`、`objects_reused`、`link_time` 以及完整 `stages_ns`（含 `package_compile`）。
- `zeno cache status` 分域报告**构建缓存**（`<root>/build/` 的 `snapshots`/`artifact`/`objects`/`links`/`deps`/`stats` 及默认模式下发现的上游 `<pkg>/build/`）与**查询缓存**（`~/.zeno/cache/` 或 `<override>/query/` 的 `snapshots`/`package-artifacts`/`module-summaries`/`file-index`/`query-index`/`query-data`/`dependency-index`/`stats`）；`zeno cache prune` 支持 `--scope all|build|query` 按配额（默认 2048 MB，可通过 `--max-mb` 或 `ZENO_CACHE_MAX_MB` 配置）从最旧不可变数据块开始执行 LRU 清理。

---

### 2.10 `zeno outline` 与 `zeno search`

`outline --module-graph` 额外输出 `rootModules`。成功时按编译器模块顺序给出当前目标纳入的根包模块（包括没有公开声明的模块），字段为 `module`、`file`、`hasImpls`（是否存在已解析的实现记录）和 `imports`。后者只含解析成功的根包内直接 `use` 边，去重。失败时为 `null`。位置参数和 `--deps` 不改变这张根包图。它不描述类型推导、实现选择或所有语义依赖，不能单凭缺少导入边判定缓存一定有效。

搜索可用 `-i`/`--ignore-case`（ASCII 大小写不敏感）、`--receiver <类型>`、`--param <类型>`、`--returns <规范类型>`、`--effect <声明的效果标注>`、`--failure option|result|plain` 取交集；使用任一过滤器时可省略名称。每项输出同时附带 `startLine`/`startColumn`/`endLine`/`endColumn` 与字节区间。类型和标注精确匹配返回的 `returnType`、`declaredEffects` 拼写。失败策略依据返回类型的内建身份，`plain` 仅指非 Option/Result，不保证不会 panic；未声明的效果不作为承诺。

### 2.10b `zeno callers` 与 `zeno impls`

```sh
zeno callers <path> <symbol> [--deps] [--json]
zeno impls <path> <type-or-interface> [--deps] [--json]
```

- `callers` 基于只读语义调用图与单态化基定义反查工作区生产调用者（`callers[]`）与关联测试（`tests[]`），每条包含行列与字节区间，并显式报告 `externalCallers: "unknown"` 与检索覆盖范围。
- `impls` 基于声明表反查目标类型的固有方法（`inherentMethods[]`）与已实现接口（`implementedInterfaces[]`），或目标接口的全部实现类型（`implementingTypes[]`），并显式报告 `externalImpls: "unknown"`。

`zeno outline <path> [qualified-module]` 列出当前包的公开声明；给定模块限定名时只列该模块。`zeno search <path> <name-fragment>` 在同一范围按区分大小写的限定名子串搜索，包括类型名、方法名与模块路径。例如在 `lib/zeno/alloc` 中搜索 `Vec.tryPush`。同名保留各个位置。

两条命令都输出单行 JSON，可显式加 `--json`。结果含 `schemaVersion: 1`、`tool`、`scope: "root-public"`、`queryStatus`、`items` 与 `diagnostics`。每项给出 `symbol`、`kind`、`module`、文件和字节范围；顶层声明带可用于 `use` 的 `importPath`，成员的该字段为 `null`。不输出实现体或私有项。查无匹配返回空数组与退出码 0；清单或名称解析失败返回 `queryStatus: "error"` 与退出码 1。这里的成功仅指名称解析，不替代 `check`。当前不支持按参数类型检索。

加 `--deps` 把两条命令的范围扩到根包和清单声明的直接依赖（`scope: "root-and-direct-public"`）。不会列出仅传递可达的包。筛选仍按规范限定名，每项额外给出声明所在的 `package`；`importPath` 与 `receiverImportPath` 则使用根清单中的依赖键。例如 `kit` 指向包 `upstream` 时，找到的类型是 `upstream.api.Reader`，实际导入用 `kit.api.Reader`。

`coverage.indexedDependencies` 和 `unindexedDependencies` 按根清单依赖键列出本次能、不能检索的范围。有当前目标的已解析模块才计入已索引，即使没有公开声明。全部已索引为 `complete`；有依赖未提供模块为 `partial`，保留能搜索的条目。解析失败为 `unavailable`，保留诊断；根清单可读时将其依赖键列为未索引。`partial` 或 `unavailable` 的空结果不能当作没有该 API 的依据。

对当前包公开类型的固有方法，结果还提供 `receiverImportPath`：例如 `alloc.vec.Vec.tryPush` 的接收者可通过 `use alloc.vec.Vec` 导入。此路径来自解析后的实现目标；接口实现、无可导入目标或非方法项不提供该字段。

解析到的函数和方法附带声明签名 `signature`。当直接依赖已发布为仅含产物的 `.zpkg` 时，按当前目标和编译器身份读取接口摘要；不用还原生产者源码，临时接口计算不会写入用户查询缓存。

### 2.11 `zeno diff`

`zeno diff <包> --against <目录或 Git 版本> [--api] [--effects]` 使用与工作区 preview 相同的 JSON 协议、退出码及语义比较。查看 `apiChanges` 的前后值与变化字段、`affected` 的可见调用者，以及 `workspace.blackBoxTests` 的关联黑盒测试。没有执行的测试保留其状态；外部消费者的范围是 `unknown`。命令不会扫描所有下游仓库。

### 2.12 `zeno fmt` 与 `zeno lsp`

`zeno fmt <源文件.zn|目录> [--check] [--write|-w]` 对单文件默认将格式化源码写到标准输出；`--check` 只比较，已符合返回 0，需要格式化返回 1；`--write` 原子原地写回；传入目录时须配合 `--check` 或 `--write` 递归处理全部 `.zn` 源码（跳过 `build`/`out`/`target` 与隐藏目录）。格式化按括号深度统一缩进并折叠连续 3 行以上空行，不改写字面量与普通注释。可执行的[惯用法速查](../../examples/idioms.zn)（<4 KiB）随 examples 进入 CI。

`zeno lsp [workspace] [--cache-dir <dir>] [--jobs N]` 是基于标准 JSON-RPC 2.0（`Content-Length` 帧）的常驻 IDE 语言服务：使用独立读入线程合并同一 URI 的连续 `didChange` 并响应 `$/cancelRequest` 取消；协商 UTF-8/UTF-16 位置编码与完整 RFC 3986 URI 编解码；按每个打开文件的路径向上自动定位最近 `Zeno.toml`（无清单时自动回退单文件模式，原生支持无根清单的多包单仓），为最近 4 个包根常驻带 O(1) 哈希索引的内存 `(ResolvedPackage, SemaState)` 快照并复用查询缓存；函数体内编辑走单函数快速重降级路径，输入期语法残缺时保留最近有效（LKG）语义快照以保证补全/悬停不断流；支持 `publishDiagnostics`（未保存覆盖层与 `workspace/didChangeWatchedFiles` 磁盘失效）、`hover`、`definition`（含 `use` 导入与上游泛型方法模板回溯）、`implementation`、`references`（函数按需物化精确 `callSpans` + 跨热包引用、字段/变体 HIR 语义精确匹配）、`documentSymbol`、`workspace/symbol`、`codeAction`（按请求区间裁剪并映射 `suggestions[].edits`）、`completion`（链式点号补全、LKG 残缺语法补全与智能 `use` 插入位置）、`signatureHelp`、`inlayHint`（视口裁剪的局部变量推断类型与 `@May(...)` 效果提示）、`codeLens`（`example` 与裸 `requires`/`ensures` 契约验证入口）、`formatting`（直连 `zeno fmt`）以及 `prepareRename`/`rename`。仓库内另提供薄 VS Code 扩展脚手架 [editors/vscode/](../../editors/vscode/README.md)。

### 2.13 `zeno verify`

运行统一形式化验证引擎（内置确定性纯 Zeno 线性/等价类/位掩码/中点/量词内核 + 可选外部 SMT-LIB2 求解器 + 内容寻址验证账本 + Trust Ledger）：

```sh
zeno verify <file.zn | dir> [--tier 0|1|2] [--strict] [--audit-trust] [--mir-wp] \
  [--bmc-depth <N>] [--verify-proofs] \
  [--solver auto|z3|cvc5|none] [--timeout-ms <N>] \
  [--jobs <1..32>] [--cache-dir <dir>] [--no-cache] \
  [--emit-ledger <file>] [--check-ledger <file>] \
  [--emit-counterexample | --no-counterexample] \
  [--filter <pattern>] [--manifest <Zeno.toml>] [--json]
```

- 默认 `--solver=none` 仅使用内置 100% 确定性纯 Zeno 求解内核（零外部依赖，含溢出检查线性算术内核、全机器位宽与精确回绕语义、带类型守卫的幽灵集合公理、`spec fun` 有界展开、泛型 Trait 契约派发、纯闭包摘要、`&mut` Prophecy 与切片区间 `writes a[lo..hi]`、接口里氏替换、自动证明的循环不变式推断、默认启用的 MIR CFG Loop-Cut 单公式 WP 与 `Mutex<T>`/`await` 并发不变式检查）；`--solver=auto|z3|cvc5` 仅在 `zeno verify` 中对内置内核返回 `unknown` 的义务通过常驻增量 SMT 会话（`push`/`pop`，支持 Array `select`/`store`、精确 BitVec 回绕与量词 `:pattern` 触发器）调用外部 SMT-LIB2 求解器（支持 `--jobs N` 并行分片并按原序确定性归并），绝不影响 `zeno check`/`build` 接受判定。
- `--tier 0|1|2`（可由 `Zeno.toml [verify] tier` 默认指定）：Tier 0 仅在 `refuted` 或账本失败时报错；Tier 1 额外阻断契约/接口里氏替换/帧写入/`@NoPanic` 硬义务上的 `unknown`；Tier 2 阻断任意 `unknown` 并禁止 `trust assume`。
- MIR CFG 单公式 WP 默认开启（仍兼容 `--mir-wp` 显式参数）：在降低后的 MIR CFG 上利用 Loop-Cut 环路切割、`MirPlace` 投影、精确 `old(...)` 快照与 `&mut` Prophecy 消除菱形路径爆炸，并支持直接在 MIR 语句上标记已证检查消除。
- `--bmc-depth <N>`：对剩余 `unknown` 的含循环函数执行至多 `N` 轮有界循环展开（BMC），仅在发现具体可达执行路径违反目标时将 `unknown` 升级为 `refuted` 并给出迭代深度与可重放反例（绝不将任何义务误标为 `proved`）。
- `--verify-proofs`：配合 `--solver=z3` 启用独立纯 Zeno Z3 证明证书检查器（`smtProofCheck`），开启 `(set-option :produce-proofs true)` 与 `(get-proof)`，独立校验 `(asserted P)` 叶子完全匹配发出断言、推理规则合法性、Farkas 线性组合系数与根节点结论 `false`；校验失败时 fail-closed 降级为 `unknown`（将 Z3 移出可信计算基 TCB）。
- 默认在查询缓存目录下启用**函数级内容寻址增量证明缓存**、**跨包 `.zcs` 契约摘要**与**义务级 SMT 缓存**（仅依赖函数自身源码与被调函数的公开契约/不变式/getter 摘要，修改函数实现体不失效其余函数）；传入 `--no-cache` 强制执行冷验。
- 每条未证出（`unknown`）或证伪（`refuted`）义务附带面向人类与 AI 的 `hint`、`suggestedClause` 与 `activeAssumptions`（文本与 `--json` 及 `zeno context --function --json` 均输出），摘要包含 `trustBudget`；求解超时永远保持 `unknown`，绝不误报为 `refuted`；求解器返回 `sat` 时提取具体参数反例并默认合成可重放 `example counterexample_...` 片段。
- `--strict` 将任意剩余 `unknown` 义务视为失败（返回退出码 `1`）；默认仅当存在 `refuted` 义务或 `--check-ledger` 不匹配时返回 `1`。
- `--emit-ledger <file>` 写出绑定目标 triple、指针位宽、验证器版本、义务内容哈希与 `trustDeps` 的验证账本 JSON；`--check-ledger <file>` 可在无外部求解器环境下离线校验账本一致性，源码/契约/目标变更导致哈希漂移时立即失败。
- `--audit-trust` 输出该包全部 `trust-block`、`trust-extern` 与 `trust-assume` 清单；`--json` 输出 `tool: "zeno-verify"` 结构化报告。

### 2.14 `zeno daemon`

管理按工作区隔离的纯 Zeno 常驻编译服务 `zenod`：

```sh
zeno daemon <status|stop> [workspace] [--cache-dir <dir>]
```

- 统一单实例常驻服务 `zeno-daemon` 由 `check`/`build`/`test`/`api` 始终透明自动拉起（按 `(compilerDigest, toolchainEnv)` 隔离全局端点，通过原子目录选主避免并发双启，内置多工作区 LRU 缓存池，默认最多 6 个热工作区、内存上限 `1024 MiB`，空闲 `60s` 收缩冷工作区、`300s` 无活动自动退出，维护后台文件监听、单调 `revision`、常驻文件/模块/查询摘要缓存与进程内 `libLLVM` 编译/MCJIT 测试执行）；`status` 查询运行状态、PID、`revision` 与缓存计数；`stop` 优雅停止（内部同时支持 `start` 与 `stdio`）。

## 3. 输出流与诊断 JSON Lines 契约

诊断的 `suggestions[]` 给出可复查的下一步，按语义阶段现场信息分级：`applicability` 为 `machine_applicable`（如唯一可见公开声明的缺失 `use` 导入）、`maybe_incorrect`（如唯一拼写相近的本地符号、无后续使用且非借用参数的 `move ` 插入）或 `needs_review`（如存在歧义候选导入、借用参数消费、后续仍使用的拥有值移动、效果违规，此时 `edits: []`）。每条 `edits[]` 项带 `file`、`startByte`/`endByte`、`startLine`/`startColumn`/`endLine`/`endColumn` 与 `replacement`。未附专门建议的错误回退到按错误码提供的 `needs_review` 审查动作。未解析的裸函数调用在标签中列出根包内全部同名公开函数，不自动选择有歧义的导入。

- **默认文本模式**：
  - 人类可读诊断输出到 **`stderr`**；
  - 正常命令输出（如 `zeno api --update` 变更摘要、编译产物路径）输出到 `stdout`。
- **`--json`**：
  - 每条诊断为单行 JSON 对象（JSON Lines），按[诊断协议](COMPILATION.md#诊断协议)的 `schemaVersion: 1` 格式输出到 **`stdout`**；
  - 严格按 `(package, file, primarySpan.startByte, code)` 稳定排序；
  - 零诊断时 `stdout` 为空且退出码为 `0`；
  - 相同输入在相同逻辑路径映射下产生的 JSON Lines 必须确定性且逐字节一致。

---

## 4. `tests/spec/` 样例格式与规格测试驱动契约

统一测试驱动 `scripts/run_spec_tests.py` 以 `--compiler <path>` 驱动 `zeno` 按目录分类验收：

| 目录 | 调用方式 | 期望行为 |
| --- | --- | --- |
| `tests/spec/compile-pass/*.zn` | `zeno test <file.zn> --json` | 退出码 `0`、零错误诊断且所有 `example` 的 `expect` 通过 |
| `tests/spec/compile-fail/*.zn` | `zeno check <file.zn> --json` | 退出码 `1`；每个含 `// expected-error[E....]` 的行必须匹配同文件同行同错误码的 JSON 诊断，不得以其他错误或 ICE 蒙混通过 |
| `tests/spec/manifest-pass/*.toml` | `zeno manifest-check <file.toml> --json` | 退出码 `0`、零错误诊断 |
| `tests/spec/manifest-fail/*.toml` | `zeno manifest-check <file.toml> --json` | 退出码 `1`；每个含 `# expected-error[E....]` 的行必须匹配同行同错误码的 JSON 诊断 |
| `tests/spec/package-fail/<case>/` | `zeno package-check <case-dir> --json` | 退出码 `1`；匹配目录内 `Zeno.toml` 或 `Zeno.lock` 中 `# expected-error[E....]` 标记的错误码与行号 |
| `tests/spec/codegen-*`、`incremental-*` | `zeno layout-check --json` / `zeno incremental-check --json` | 校验 TOML 内 `[expect.layout]`、`[expect.mir]`、`[expect]` 断言 |
| `tests/spec/context-query/<case>/` | 按目录内 `case.json` 的 `steps` 逐条运行 `zeno context ... --json`；`capture` 可保存某字段，后续步骤用 `sameAsCaptured` 断言一致 | 校验退出码、`queryStatus`/`sourceStatus`、目标类型与事实、失效事实、可用性、候选、草稿覆盖、跨命令快照一致性及歧义/无目标结果；`unchanged` 列出的源文件保持字节不变 |
| `tests/spec/patch-preview/<case>/` | 按目录内 `case.json` 的 `steps` 运行 `zeno preview ... --json [--run-affected]`；支持 `capture`、`sameAsCaptured` 与 `notSameAsCaptured` | 校验公开契约差异、受影响调用方、建议/执行测试、示例依赖与差分发现、拒绝过期/重叠/越界/非 UTF-8 边界编辑、公开摘要 `E0312` 失败项及工作区文件不变 |
| `compiler/`、`lib/zeno/{core,runtime,alloc,std}/` | `zeno test <pkg> --json` | 五个包的 `package-tests` 分类：运行 `src/` 白盒 `example` 与同级 `tests/**/*.zn` 黑盒测试，退出码 `0`、零错误诊断 |
| `examples/*.zn` | `zeno test <file.zn>`（`hello.zn` 额外执行 `zeno build` 并运行二进制核对 stdout） | 普通示例退出码 `0`；延期示例要求 `check` 通过、`test` 报告同行同码的延期诊断 |

---

## 5. 验证脚本契约（`scripts/dev_verify.sh` 与 `scripts/verify_bootstrap.sh`）

- 日常快速自验证：`scripts/dev_verify.sh` 默认以 `-O0` 单趟构建 `out/debug/zeno`，并用新编译器反向 `check compiler` 与执行 `test compiler`（全部内置单元测试）；显式 `--release` 时改用 `-O3` + ThinLTO 构建优化产物，`--with-runtime` 同时产出 `libzeno-runtime.a` 与 `libzeno-runtime.bc`。
- 完整双不动点门禁：`scripts/verify_bootstrap.sh` 默认以 `-O0` 构建各代以加快本地验证；显式 `--release` 时改用 `-O3` + ThinLTO（链接运行时 `.bc`）构建并发布优化产物或种子。门禁验证运行时与编译器双不动点（`runtime1.ll == runtime2.ll`、`compiler2.ll == compiler3.ll`）、无 C++ 运行时动态库依赖、运行时与 C ABI 烟雾测试、编译器自测与真实构建及增量回归。通过后发布 `out/bootstrap/zeno`、`out/bootstrap/libzeno-runtime.a` 与 `out/bootstrap/libzeno-runtime.bc`。详见[验收文档](TESTING.md)。
- 当前仍以显式诊断门控的延后特性：未获取的远程 Git / 未接入的 Registry 依赖（`E9002`，固定 `rev` 的 Git 依赖经 `zeno fetch` 物化到本地缓存后支持完全离线构建与校验）、`panic = unwind`（`E9003`）、将 `core.panic.panic` 或 `core.panic.oom` 当作函数值（`E9006`，这两个入口可直接调用）、将需要按地址传递参数或返回借用地址的具名函数当作函数值（`E9009`，可直接调用）；`@Abi(BridgeC)` 导出包装与 C99 头文件生成及 `@Derive(Debug)` 均已支持（不可派生类型回退 `E9008`）。
