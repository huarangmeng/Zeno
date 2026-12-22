# 自举路线与实现边界

## 当前结构与一键自举验收

Zeno 现已完成 **100% 零 C++ 完全自举**：原 `compiler/stage1/` 与 `runtime/zeno/` 已正式转正为顶层 `compiler/` 与 `runtime/`，原 C++20 Stage 0 引导实现已完整封存至 `archive/stage0/` 仅作无种子冷启动兜底。

```sh
# 从 archive/stage0/ 冷启动并跑通全量双不动点 + 运行时测试 + 84/84 规格回归
scripts/verify_bootstrap.sh --from-stage0

# 已有零 C++ 种子编译器时直接纯 Zeno 双不动点复验
scripts/verify_bootstrap.sh --seed out/bootstrap/zeno2 --seed-runtime out/bootstrap/libzeno-runtime2.a

# 单独针对纯 Zeno 运行时静态库跑 4/4 ABI 烟雾测试
tests/runtime/run_smoke.sh out/bootstrap/libzeno-runtime2.a
```

| 目录 / 目标 | 角色与范围 |
| --- | --- |
| `compiler/` (`zeno`) | **正式纯 Zeno 编译器**（14 个顶层模块 + `parse/`、`resolve/`、`sema/`、`lowerMir/`、`llvm/`、`cli/` 6 个子模块目录，共 56 个 `.zn` 文件、46,204 行），全线支持 `check`/`build`/`test`/`api`/`manifest-check`/`package-check`/`layout-check`/`incremental-check` 与增量缓存 |
| `runtime/` (`zenoRuntime`) | **正式纯 Zeno 宿主运行时**（14 个 `.zn` 模块、9,649 行），经 `trust extern "C"` 直调 OS 系统库，导出 106 个无下划线 `runtime.<mod>.<name>` 符号（如 `runtime.alloc.allocate`、`runtime.vec.init`、`runtime.fs.readAll`、`runtime.panic.abort`），零 C++ 源码、零 `libc++` 依赖 |
| `tests/runtime/` | 纯 Zeno 运行时 4 套 ABI 烟雾测试（`smoke`、`collections_smoke`、`task_sync_smoke`、`host_os_smoke`）与 106 符号导出门禁 |
| `archive/stage0/` | 封存的 C++20 Stage 0 编译器、运行时与 `CMakeLists.txt`（保留用于零二进制冷启动；`verify_bootstrap.sh --from-stage0` 支持 CMake 或直接 `clang++` 并行构建） |

### 零 C++ 双不动点验收记录

- **零 C++ 纯 Zeno 产物**：`zeno2` 与 `zeno3` 仅链接系统 `libSystem.B.dylib`（零 `libc++`、零 C++ 运行时源码）；
- **运行时自举不动点**：`zeno1` 与 `zeno2` 编译 `runtime/` 产出的 `runtime1.ll` 与 `runtime2.ll` **字节级完全一致**（SHA-256 相同），产出静态库 `libzeno-runtime2.a` 通过 106/106 `runtime.<mod>.<name>` 符号校验与全部 4/4 运行时烟雾测试（含 panic/OOM 回溯与 trap 模式）；
- **编译器三代不动点**：`zeno1` → `compiler2.ll` + `zeno2`，`zeno2` → `compiler3.ll` + `zeno3`，**`compiler2.ll` 与 `compiler3.ll` 字节级完全一致**（SHA-256 相同）；
- **全量规格与示例回归**：零 C++ 的 `zeno2` 与 `zeno3` 链接纯 Zeno `libzeno-runtime2.a` 运行全量 `tests/spec` + `examples`，均达到 **84/84（100%）** 通过（0 Fail、0 Skip），且 74/74 `tests/spec` 用例在 `zeno2` 与 `zeno3` 间 JSON 诊断输出字节级一致。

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
