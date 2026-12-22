# Zeno 多人自举协作方案

本文面向多人协作推进 Zeno 自举（用 Zeno 编写并编译 Zeno 编译器），统一**完成定义、启动前待拍板事项、标准库与运行时 ABI 边界、并行工作流分工、里程碑门禁与协作协议**。语言规范和构建入口见 [自举路线](BOOTSTRAP.md) 与 [标准库](STDLIB.md)。

---

## 1. 自举完成定义（Definition of Done）

一次自举只有在同时满足以下 4 条硬门禁时才算完成：

1. **三代构建链路打通**：
   - `zeno0`（C++20 Stage 0）编译 `compiler/stage1/` → 产出 `zeno1`；
   - `zeno1` 编译 `compiler/stage1/` → 产出 `zeno2`；
   - `zeno2` 编译 `compiler/stage1/` → 产出 `zeno3`。
2. **不动点一致**：在相同源码、目标 triple、工具链与路径映射下，**`zeno2` 与 `zeno3` 发射的 LLVM IR（`.ll`）字节级完全一致**（SHA-256 相同），且最终可执行产物行为一致。
3. **规格与示例 100% 差分通过**：`zeno0`、`zeno1`、`zeno2` 全部通过 [tests/spec](../tests/spec) 的 `compile-pass` / `compile-fail` / `manifest-*` / `package-*` / `codegen-*` 与全部 [examples](../examples)，且 `--diagnostic-format json` 输出字节一致。
4. **可维护替代**：`zeno1` 的构建速度、错误诊断与可复现性满足日常开发需求，能够接替 `zeno0` 承担后续语言演进。

---

## 2. 已冻结架构决策与启动前待确认清单

### 2.1 已冻结决策（各工作流直接遵循）

| 决策项 | 冻结结论 | 原因 |
| --- | --- | --- |
| **自举语言子集** | 覆盖完整同步语法、借用返回模式 `-> [mut] T from`、三层视图、`MapSlot`、闭包、泛型静态派发、`dyn`、效果与线性事实系统、`Zeno.toml`/`Zeno.lock`/`Zeno.api` | 足够编写完整编译器且不引入额外复杂度 |
| **自举后延后项** | `async`/`await` 状态机降低（E9001）、远程 Git/Registry 拉取（E9002）、`panic = unwind`（E9003） | 避免阻塞自举关键路径；未实现路径必须稳定报对应诊断码 |
| **Stage 1 并发方式** | 同步 IO + `std.thread` 显式线程并行 + `MutexGuard<T>` | 引导期复用现有 `runtime/stage0/thread.cpp` 与 `sync.cpp`，不依赖异步状态机 |
| **代码生成后端** | **永久统一使用 LLVM**（不自研机器码后端）：Stage 0 与 Stage 1 统一发射确定性文本 LLVM IR（`.ll`），调用外部 `clang` 编译链接（Dev 用 `-O0` 低延迟配置，Release 启用完整优化） | 零 LLVM C++ API 绑定成本、聚焦语言与编译器核心、`.ll` 文本天然适合不动点逐字节 diff |
| **运行时彻底自举** | M1–M4 引导期复用 `runtime/stage0/*.cpp`（C ABI v1/v2）；**M5 用纯 Zeno 重写全部运行时并退役 `runtime/stage0/*.cpp`**，`std.sys.*` 直接通过 `trust extern "C"` 调用 OS 系统库（macOS `libSystem` / Linux `libc` / Windows `kernel32`） | 达成“编译器 100% Zeno + 运行时与标准库 100% Zeno、仓库零 C/C++ 源码”的完全自举；同时遵循各 OS 稳定的二进制调用边界（macOS/Windows 不存在稳定裸 syscall 号；Linux 后续可按需增加内联汇编直调内核的可选实现） |
| **程序入口与退出** | 支持 `fun main()`（默认退出 0）与 `fun main() -> I32`；参数经 `std.env.args()` 读取，异常提前退出用 `std.process.exit(code)` | 保持入口签名简洁，不暴露 C `argc/argv` |
| **内容摘要算法** | 统一采用 `core.hash.Sha256`（`Digest32`） | 跨平台确定性，用于 `Zeno.lock`、源码指纹与缓存键 |

### 2.2 启动前需团队签字确认的 5 项决策

建议在项目启动会上用 30 分钟逐项确认下表（均给出推荐默认项）：

| # | 待确认问题 | 推荐默认方案 | 备选方案与取舍 |
| --- | --- | --- | --- |
| **D1** | **首版自举目标平台范围** | 锁定 POSIX 64-bit：`aarch64-apple-darwin`（macOS）与 `x86_64-unknown-linux-gnu`（Linux），Clang 22 | 同步支持 Windows MSVC 会把 `host_os` 进程/路径/文件原子替换工作量翻倍，建议放到 M5 后 |
| **D2** | **标准库实现语言划分** | 纯逻辑部分（`Sha256`、`Char`、数值解析、`Text` 检索、`MutSlice.sort`、`PathBuf`）全部用**纯 Zeno** 写在 `lib/zeno/`；仅 OS/分配/集合/同步底层经 `trust extern "C"` 调 `runtime/stage0` | 全部塞进 C++ 运行时会扩大 ABI 面积且失去用标准库压测编译器的收益 |
| **D3** | **事实系统最小求解器实现** | 落地确定性**差分约束求解器**（线性不等式 $x - y \le c$ + 常量上下界 + 谓词同余表，无外部依赖） | 足以 100% 覆盖 `i < len()`、`index + 2 <= len()`、`startsWith`、`hasSlot(slot)` 和区间防溢出；无需引入重型 SMT |
| **D4** | **Stage 1 首次自举的缓存范围** | M4 达标先要求确定性 `Zeno.api`/`Zeno.lock` 与包内单机增量检查；2 GiB 全局共享缓存淘汰放到 M5 | 避免缓存淘汰策略拖慢首次三代不动点达成 |
| **D5** | **跨代规格测试驱动形式** | 仓库根新增独立轻量测试驱动脚本/工具，通过命令行统一驱动任意 `--compiler <path>`（`zeno0`/`zeno1`/`zeno2`）运行 `tests/spec` 与 `examples` 并做 JSON 差分 | 避免测试框架耦合在 Stage 0 C++ 内部导致 Stage 1 无法复用 |

---

## 3. 自举标准库与运行时 ABI v2 边界

### 3.1 标准库实现分级（对应 `lib/zeno/`）

| 优先级 | 模块 | 关键能力 | 实现归属 |
| --- | --- | --- | --- |
| **P0（M1 前必齐）** | `core.mem` / `core.option` / `core.result` / `core.traits` / `core.format` | `swap`/`replace`/`sizeOf`/`alignOf`/`offsetOf`、`Option`/`Result` 组合子、`Eq`/`Ord`/`Hash`/`Format`/`Debug` | 编译器原语 + 纯 Zeno |
| **P0（M1 前必齐）** | `core.slice` / `core.char` | `Text` UTF-8 校验/切片/查找/按行切分、`Char` ASCII 分类、`parseI64`/`parseU64`/`parseU64Radix`/`parseF64`、`Slice`/`MutSlice`、`Bytes` 端序读取 | 纯 Zeno（编译期/运行时无宿主依赖） |
| **P0（M1 前必齐）** | `alloc.vec` / `alloc.string` / `alloc.map` / `alloc.set` / `alloc.box` / `alloc.shared` | `Vec`（`at`/`atMut`/`get`/`sort`/`sortBy`/`append`）、`Buffer`、`String`（`pushChar`/`pushFormat`/`fromUtf8`）、`Map`（`MapSlot`/`find`/`at`/`atMut`/`keyAt`/`slots`/`get`）、`Set`、`Box`/`Shared` | 纯 Zeno 封装 + `runtime/stage0/collections.h` |
| **P0（M1 前必齐）** | `std.io` / `std.fs` / `std.path` / `std.env` / `std.process` | `print`/`println`/`eprint`/`eprintln`、同步 `File`、`readToString`/`writeAtomic`/`createDirAll`/`readDir`（稳定字典序）、`PathBuf`、`args`/`var`/`currentDir`、`exit`/`Command` | `PathBuf` 纯 Zeno；OS 原语走 Runtime ABI v2 |
| **P1（M2–M3 补齐）** | `core.hash` / `std.time` / `std.thread` / `std.sync` | `Sha256`/`Digest32`、`Instant`/`Duration`/`SystemTime`、`Thread`、`Mutex`/`MutexGuard`/`Atomic` | `Sha256` 纯 Zeno；其余走 Runtime ABI v1/v2 |
| **Post-Bootstrap** | `std.task` / `core.future` 异步状态机 | `async`/`await` 状态机降级与任务调度 | 自举完成后独立接入 |

### 3.2 运行时 C ABI v2 扩展清单（`runtime/stage0/host_os.h`）

延续 [runtime/stage0/README.md](../runtime/stage0/README.md) 约束：**纯 C ABI、显式版本字段、无 C++ STL/异常/隐藏堆分配、长度定界 UTF-8 字节视图**。在现有 ABI v1（分配器、集合、终止、线程、同步）之上新增以下最小宿主符号组：

| 能力域 | 建议稳定符号前缀 | 最小入口集合 |
| --- | --- | --- |
| 控制台与同步文件 | `zeno_stage0_io_*` | `write_stdout`、`write_stderr`、`file_open`、`file_create`、`file_read`、`file_write`、`file_flush`、`file_close` |
| 文件系统 | `zeno_stage0_fs_*` | `read_all`、`write_atomic`、`create_dir_all`、`remove_file`、`remove_dir_all`、`rename`、`metadata`、`canonicalize`、`read_dir` |
| 环境与参数 | `zeno_stage0_env_*` | `argc`、`argv_at`、`get_var`、`current_dir` |
| 子进程与退出 | `zeno_stage0_proc_*` | `exit`、`run_command`（同步执行并捕获退出码、stdout、stderr） |
| 单调与墙钟时间 | `zeno_stage0_time_*` | `monotonic_nanos`、`wall_unix_secs` |

> **协作解耦要点**：`host_os.h` 在 **M0** 冻结后，WS-1（运行时实现）、WS-5（Stage 0 运行时符号注册与降级）、WS-8（Stage 1 代码生成）即可完全并行开发。

---

## 4. 多人并行工作流划分（WS-1 ~ WS-8）

采用**按目录硬隔离 + 契约先行**的方式拆分为 8 条工作流，支持 **2–3 人精简合并**或 **6–8 人满编并行**。

### 4.1 工作流依赖图

```mermaid
flowchart LR
    M0["M0: 契约与 ABI v2 冻结"]
    WS1["WS-1: 运行时 ABI v2 与标准库"]
    WS2["WS-2: Stage 0 词法/语法前端"]
    WS3["WS-3: Stage 0 清单/包图/CLI"]
    WS4["WS-4: Stage 0 语义/借用/事实升级"]
    WS5["WS-5: Stage 0 MIR/LLVM 后端与链接"]
    WS6["WS-6: Stage 1 前端与包解析 (Zeno)"]
    WS7["WS-7: Stage 1 语义/借用/MIR (Zeno)"]
    WS8["WS-8: Stage 1 代码生成与差分测试"]
    M4["M4: 三代不动点验收"]

    M0 --> WS1
    M0 --> WS2
    M0 --> WS3
    M0 --> WS6
    M0 --> WS8
    WS1 --> WS5
    WS2 --> WS4
    WS3 --> WS4
    WS4 --> WS5
    WS6 --> WS7
    WS5 --> WS7
    WS5 --> WS8
    WS7 --> WS8
    WS8 --> M4
```

### 4.2 工作流职责与独占目录边界

| 工作流 | 独占/主责目录 | 上游依赖契约 | 核心交付物 | 验收方式 |
| --- | --- | --- | --- | --- |
| **WS-1 运行时与标准库** | `runtime/stage0/host_os.*`、`runtime/stage0/tests/`、`lib/zeno/` | `docs/STDLIB.md`、ABI v2 头文件 | `host_os` 静态库与烟雾测试；`core`/`alloc`/`std` 纯 Zeno 实现与 `trust extern` 包装 | `sh runtime/stage0/tests/run_smoke.sh` + `ctest` |
| **WS-2 Stage 0 源码前端** | `compiler/stage0/src/lexer.*`、`parser.*`、`ast.*` | `docs/GRAMMAR.md`、诊断 JSON v1 | `.zn` 词法/递归下降语法分析器、UTF-8 字节 span、错误恢复、AST 黄金快照测试 | `ctest -R frontend` + 语法正反样例 |
| **WS-3 Stage 0 包与 CLI** | `compiler/stage0/src/manifest.*`、`package_graph.*`、`cli_main.cpp` | `docs/MANIFEST.md`、`PACKAGE.md`、`MODULES.md` | `Zeno.toml`/`Zeno.lock` 解析、模块依赖图、`Zeno.api` 读写与 `zeno` 可执行入口（`check`/`build`/`test`/`api`） | `manifest-*` 与 `package-*` 全量通过 |
| **WS-4 Stage 0 语义升级** | `compiler/stage0/src/type_check.*`、`ownership_check.*`、`effect_check.*`、`fact_check.*`、`hir_*` | `docs/SAFETY.md`、`CONTRACTS.md`、`SPEC.md` | 从 v0.2 升至最新规范：三层视图、借用返回 `-> [mut] T from`、`MapSlot`、`MutexGuard`、自动投影、`@May`、线性事实系统、`const fun` | `tests/spec/compile-pass` 与 `compile-fail` 100% 通过 |
| **WS-5 Stage 0 后端与链接** | `compiler/stage0/src/mir_*`、`monomorphization.*`、`llvm_lowering.*`、`runtime_*` | `docs/IR.md`、`LAYOUT.md`、ABI v2 | 补齐整数检查、借用返回指针降级、`MutexGuard` 清理边、`dyn` 胖指针、接入 `host_os` 符号与外部 `clang` 链接 | 编译并运行全部 [examples](../examples)（Dev/Release 行为一致） |
| **WS-6 Stage 1 前端（Zeno）** | `compiler/stage1/src/{diag,lex,parse,ast,toml,pkg}/` | `docs/GRAMMAR.md`、`MANIFEST.md`、诊断 JSON v1 | 纯 Zeno 诊断器、词法/语法器、TOML/清单解析、模块与锁文件解析 | 与 `zeno0` AST/诊断 JSON 差分一致 |
| **WS-7 Stage 1 语义与 MIR（Zeno）** | `compiler/stage1/src/{hir,sema,borrow,effect,fact,mir}/` | `docs/SAFETY.md`、`CONTRACTS.md`、`IR.md` | 纯 Zeno 名称解析、类型检查、来源/借用验证、效果/事实检查、MIR 降级与单态化 | 与 `zeno0` 通过全部 `tests/spec` 且错误码/位置字节一致 |
| **WS-8 Stage 1 后端与验证体系** | `compiler/stage1/src/{codegen,api,cli}/`、`scripts/verify_bootstrap.sh`、`tests/spec/` 驱动 | LLVM IR 规范、ABI v2、诊断 JSON v1 | 纯 Zeno LLVM IR `.ll` 发射、`Zeno.api` 生成、`clang` 驱动；跨代差分测试器与三代不动点验证脚本 | `zeno0 → zeno1 → zeno2 == zeno3` CI 绿灯 |

> **如何让 Stage 1 团队在 M0–M1 期间不空转？**
> 在 `zeno0` 尚未能编译大型 Zeno 工程之前，WS-6/7/8 可以先完成：① 冻结 `compiler/stage1/` 模块与数据结构骨架；② 编写 `lib/zeno` 纯 Zeno 模块（`Sha256`、`Char`、`parseInt`、`PathBuf`、`sort`）；③ 补齐 [tests/spec](../tests/spec) 规格样本库与跨代差分测试驱动（WS-8 先用来验 `zeno0`！）。一旦 M1 跑通基础编译，Stage 1 各子模块即可按自底向上顺序立刻接入编译和 `example` 单测。

### 4.3 团队规模配比建议

- **2–3 人精简模式**：
  - 成员 A：`WS-1 + WS-5`（运行时、标准库、LLVM 后端与链接）
  - 成员 B：`WS-2 + WS-3 + WS-4`（Stage 0 前端、包驱动与语义升级）
  - 成员 C：`WS-6 + WS-7 + WS-8`（差分测试框架先行，随后主导 Stage 1 推进，M2 后全员合流攻克 Stage 1）
- **5–8 人并行加速模式**：
  - 按 `WS-1` ~ `WS-8` 1 对 1 认领，每条工作流设 1 名 Owner 负责该目录代码评审与里程碑签收。

---

## 5. Stage 1 自举编译器目录蓝图

`compiler/stage1/` 本身是一个标准 Zeno 包（严格遵守 [模块规则](MODULES.md) 的小驼峰路径约定，所有内部符号均使用索引/句柄如 `NodeId`/`TypeId`/`BlockId` 风格，零 `async` 依赖）：

```text
compiler/stage1/
  Zeno.toml                 # kind = "application", dependencies = { std = "builtin" }
  Zeno.api                  # 若拆分库包则提交公开摘要
  src/
    main.zn                 # 入口 fun main() -> I32，参数分发与退出码
    cli.zn                  # check / build / test / api / explain 命令编排
    diag.zn                 # Span、错误码 E0001–E9003、稳定排序与 JSON Lines 输出
    lex.zn                  # UTF-8 词法分析器
    ast.zn                  # 扁平化 Arena/Vec 索引式 AST（NodeId）
    parse.zn                # 递归下降语法分析器与错误恢复
    toml.zn                 # 子集 TOML 解析（供 Zeno.toml / Zeno.lock）
    manifest.zn             # 清单校验与目标/授权检查
    package.zn              # 工作区、包图、模块解析与 Zeno.lock 读写
    hir.zn                  # 名称绑定、可见性、impl 索引与默认 from 补全
    typeCheck.zn            # 类型检查、泛型约束、自动投影与 dyn 校验
    borrowCheck.zn          # 三层视图、借用返回、来源传播、初始化与清理边验证
    effectCheck.zn          # 效果推导、透明泛型、@May 封闭世界与 Zeno.api 摘要
    factCheck.zn            # 差分约束线性事实求解与 @Requires/@Ensures/@NoPanic
    ctfe.zn                 # const fun 编译期求值与物化
    mir.zn                  # MIR CFG 降低、drop 标记、单态化与确定性布局计算
    llvmEmit.zn             # 确定性文本 LLVM IR (.ll) 发射与运行时符号收集
    linker.zn               # 调用 clang 编译 .ll -> .o 并按需链接 runtime 静态库
```

---

## 6. 里程碑与自动化门禁（M0 → M5）

每个里程碑必须有**可重复执行的命令门禁**，不达标不进入下一阶段的合流：

| 里程碑 | 核心目标 | 参与工作流 | 自动化验收门禁 |
| --- | --- | --- | --- |
| **M0：契约冻结** | 拍板 2.2 节 5 项决策；冻结 [host_os.h](../runtime/stage0/host_os.h) ABI、诊断 JSON、[CLI 契约](CLI_CONTRACT.md) 与差分测试驱动骨架 | 全体、WS-1、WS-8 | `host_os.h` C/C++20 语法校验与烟雾测试通过；`tests/spec` 测试驱动可执行并输出结构化报告 |
| **M1：Stage 0 垂直打通** | `zeno0` 能解析 `.zn`、编译单/多文件包、链接 `runtime` 并运行基础程序 | WS-1、WS-2、WS-3、WS-5 | `zeno0 build` 编译并运行 `hello.zn`、`raiiBuffer.zn`、`theme.zn`、`removePrefix.zn`；退出码与输出正确 |
| **M2：Stage 0 全规格对齐** | Stage 0 补齐最新借用返回、三层视图、`MapSlot`、`MutexGuard`、事实系统、效果与 `Zeno.api` | WS-3、WS-4、WS-5、WS-8 | `zeno0` 100% 通过 `tests/spec/`（不含 `async` E9001 外全部正反样本）与全部同步 `examples/`；`lib/zeno` 纯 Zeno 模块单测全绿 |
| **M3：Stage 1 前端与语义对齐** | `zeno0` 可编译 `compiler/stage1`（至少至 `zeno1 check`）；前端与语义结果与 `zeno0` 对齐 | WS-6、WS-7、WS-8 | `zeno1 check` 通过全部 `tests/spec/`，与 `zeno0 check --diagnostic-format json` 逐字节一致 |
| **M4：首次三代自举不动点** | `zeno1` 完成 MIR/LLVM 发射与链接，跑通 `zeno0 → zeno1 → zeno2 → zeno3` | WS-7、WS-8、全员收敛 | `scripts/verify_bootstrap.sh` 全绿：**`zeno2` 与 `zeno3` 产出的 `.ll` 文件 SHA-256 完全一致**，全部规格用例与示例通过 |
| **M5：完全自举与工程化** | 用纯 Zeno 重写运行时（`std.sys` 经 `trust extern "C"` 直连 OS 系统库），退役 `runtime/stage0/*.cpp`；补齐全局缓存预算、`zeno context`/`inspect`/`diff`、性能验收与 `async` 状态机立项 | 全体 | 零 C/C++ 源码下再次通过三代不动点 `zeno1 → zeno2 == zeno3`；满足 [PERFORMANCE.md](PERFORMANCE.md) 增量构建与缓存预算指标；归档 `zeno0` 为可选引导快照 |

---

## 7. 多人协作与防冲突协议

### 7.1 跨团队冻结契约（Contract Files）

以下 5 类文件属于**全局公共契约**，任何工作流不得在业务 PR 中顺手修改；确需调整时必须单独提小型契约 PR，并获得所有下游工作流 Owner 批准：

1. `runtime/stage0/zeno_stage0_runtime.h`、`collections.h`、`sync.h`、`host_os.h`（运行时 C ABI）；
2. `compiler/stage0/src/frontend_bridge.h`（Stage 0 前端 → 降级/语义 → CLI 桥接契约）；
3. `lib/zeno/{core,alloc,std}/src/*.zn` 公开签名（标准库 API）；
4. `docs/GRAMMAR.md`、`docs/COMPILATION.md` 与 [CLI_CONTRACT.md](CLI_CONTRACT.md) 中的错误码、命令行参数与诊断 JSON Schema v1；
5. `tests/spec/` 的标记格式与差分测试脚本协议；
6. `compiler/stage1/src/{ast,hir,mir}.zn` 核心 IR 数据结构定义（M2 冻结给 WS-6/7/8 共用）。

### 7.2 分支、PR 与代码评审纪律

- **短分支小 PR**：每个功能 PR 控制在单条工作流目录内，尽量小于 400–600 行，24 小时内合入主干，避免长期特性分支积压冲突；
- **规范驱动测试先行**：每实现一条语言/语义规则，必须在同一 PR 中补齐对应的 `tests/spec/compile-pass` 与 `compile-fail` 样本；
- **确定性红线**：Stage 0 与 Stage 1 中所有影响输出顺序的遍历（诊断列表、`Zeno.api`、`Zeno.lock`、LLVM IR 符号/函数发射顺序、目录遍历）**严禁依赖哈希表迭代顺序或线程完成顺序**，必须显式排序，否则会在 M4 破坏不动点；
- **CI 四道固定检查**：
  1. `ctest`（Stage 0 C++ 组件测试 + 运行时烟雾）；
  2. `zeno0` 全量 `tests/spec` 与 `examples` 回归（M1 起启用）；
  3. `zeno0` vs `zeno1` 差分测试（M3 起启用）；
  4. 每日/合入前 `zeno0 → zeno1 → zeno2 == zeno3` 不动点校验（M4 起启用）。
