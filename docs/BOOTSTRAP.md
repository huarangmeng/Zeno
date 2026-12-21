# 自举路线与实现边界

## 当前构建

顶层 CMake 在 POSIX 主机上构建 C++20 组件。需要 CMake 3.25 及以上、Threads，测试使用 Clang 21 校验 C 绑定与 LLVM IR。若系统默认 Clang 版本不同，显式传入可执行文件。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DZENO_LLVM_CLANG=/path/to/clang-21
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

`-DBUILD_TESTING=OFF` 只构建静态库。独立运行时还可用 `sh runtime/stage0/tests/run_smoke.sh` 检查 ABI 与失败路径，见 [运行时说明](../runtime/stage0/README.md)。

| 目标 | 可运行范围 |
| --- | --- |
| `zeno-stage0-core` | `.zn` 源码词法/语法前端、`Zeno.toml`/`Zeno.lock` 清单与包图、结构化 AST 图、类型/借用/效果/差分约束事实检查、HIR、MIR、部分编译期求值、特化、并行调度、增量存储、C 绑定与桥接、LLVM 降低 |
| `zeno` | 命令行驱动：已可运行 `manifest-check`、`package-check` 与后端 LLVM/`clang` 链接框架；`check`/`build`/`test`/`api` 尚待接入前端到 HIR 桥接 |
| `zeno-stage0-runtime-hosted` | 原生分配、集合存储、终止、线程、同步、任务原语与宿主 OS ABI v2（POSIX `io`/`fs`/`env`/`process`/`time`） |
| `zeno-stage0-runtime-freestanding` | 独立 trap 入口 |

`zeno-stage0-core` 已补齐 `.zn` 前端、清单/包图与最新借用/视图/效果/事实检查组件，`scripts/run_spec_tests.py` 与 `scripts/verify_bootstrap.sh` 跨代测试与不动点脚本已就位；但 `zeno` 驱动中的源码前端到 HIR/后端桥接与自举编译器（`compiler/stage1/`）仍待 M1–M4 接通。内建库中的纯 Zeno 算法（`Sha256`、`Char`/数值解析、`Text`/`MutSlice`、`PathBuf`）已就绪，待 M1 接通后随统一驱动验收。

## 自举范围与延后边界

为避免自举被非核心特性阻塞，明确区分**自举必需子集**与**自举后能力**：

- **自举必需**：完整 `.zn` 语法（含借用返回模式、`MapSlot`、`Box`/`Shared`/`MutexGuard` 自动投影、闭包、泛型静态派发、`dyn`、`@Pure`/`@NoAlloc`/`@NoPanic`/`@May`、线性事实系统、确定性清理）、`Zeno.toml`/`Zeno.lock`/`Zeno.api`、宿主同步标准库与引导期运行时 ABI v2、LLVM IR 文本发射 + 调用外部 `clang` 链接。
- **自举后接入（期间显式报对应诊断码，不静默降级）**：`async`/`await` 状态机降低（E9001）、远程 Git/Registry 拉取（E9002）、`panic = unwind`（E9003）。后端永久统一使用 LLVM（不自研机器码后端），Dev 与 Release 通过不同 LLVM 优化配置区分。

## 接入顺序与三代不动点验收

1. **运行时与标准库**：在 `runtime/stage0` 新增宿主 OS C ABI v2（`io`/`fs`/`env`/`process`/`time`）并跑通烟雾测试，同步固定 `lib/zeno` 内建声明。
2. **Stage 0 源码前端**：按 [语法](GRAMMAR.md) 构建 `.zn` 词法/语法分析器、UTF-8 位置跟踪与错误恢复，接入 `zeno-stage0-core`。
3. **Stage 0 语义与契约升级**：对齐三层视图、借用返回模式 `-> [mut] T from`、`from` 跨调用传播、`MapSlot` 事实、透明效果与封闭世界接口、整数检查和 `const fun`。用 [tests/spec](../tests/spec) 全量正反样本验收。
4. **Stage 0 驱动与代码生成**：接入 `Zeno.toml`/`Zeno.lock`、包图、`Zeno.api` 比对与 `zeno check`/`build`/`test` CLI；完成内建库代码生成、LLVM IR 发射与 `clang` 链接，能编译运行全部 [examples](../examples)。
5. **Stage 1 自举、三代不动点与运行时退役**：在 `compiler/stage1/` 用 Zeno 实现自举编译器，统一发射文本 LLVM IR 并调用外部 `clang` 编译链接，按三代验证：
   - `zeno0`（C++20）编译 `compiler/stage1` → 产出 `zeno1`；
   - `zeno1` 编译 `compiler/stage1` → 产出 `zeno2`；
   - `zeno2` 编译 `compiler/stage1` → 产出 `zeno3`；
   - 验收门禁：`zeno1`/`zeno2` 通过全部 `tests/spec` 与 `examples` 且 JSON 诊断字节一致；**`zeno2` 与 `zeno3` 发射的 LLVM IR（`.ll`）字节级完全一致**（达成不动点）；
   - 达成不动点后，用纯 Zeno 重写全部运行时与标准库（`std.sys` 经 `trust extern "C"` 直接调用目标 OS 的 C ABI 系统库，零 C/C++ 源码），退役 `runtime/stage0/*.cpp` 并复验三代不动点。

多人并行分工、模块边界、跨团队契约冻结与里程碑门禁见 [多人自举协作方案](SELF_HOSTING.md)。
