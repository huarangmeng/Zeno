# `archive/stage0/` AI 指南（封存的 C++20 Stage 0 冷启动种子）

> **重要警告：本目录已封存，日常开发不要修改！**
> 正式编译器位于顶层 `compiler/`，正式运行时位于顶层 `runtime/`。日常产物（`zeno2` / `zeno3` / `libzeno-runtime*.a`）与本目录**零依赖**。

## 1. 本目录的唯一用途

仅当环境中没有任何预编译的纯 Zeno 种子编译器（或显式执行 `scripts/verify_bootstrap.sh --from-stage0`）时，用于冷启动构建临时 C++20 引导编译器 `zeno0` 和引导运行时 `libzeno-stage0-runtime-hosted.a`，编译出第一代纯 Zeno `zeno1`；从 `zeno1` 产出 `runtime1` + `zeno2` 起彻底脱离 C++ 运行时。

## 2. 目录结构

| 路径 | 内容 |
| --- | --- |
| `CMakeLists.txt` | 顶层 CMake 工程（`ZenoStage0Archive`，C++20 + CTest） |
| `compiler/` | C++20 Stage 0 编译器源码（`src/*.cpp` 共 29 个源文件，库 `zeno-stage0-core` + 可执行 `zeno`）与 23 个 C++ 组件/CLI 单元测试（`tests/*_test.cpp`） |
| `runtime/` | 历史 C++20 Stage 0 运行时（`allocator`/`collections`/`failure_abort`/`failure_trap`/`host_os`/`sync`/`task`/`thread.cpp`）与 4 个烟雾测试（注：此处导出历史 `zeno_stage0_*` 符号，而非正式的 `runtime.<mod>.<name>`） |

## 3. 什么时候需要/不需要碰这里？

- **不需要碰**：常规修改 `compiler/` 逻辑、修 bug、改 `runtime/`、改 `lib/zeno/`、增补 `tests/spec/` —— 只需复用纯 Zeno 种子验证即可。
- **极少数需要碰的情况**：只有在你**向 `compiler/` 自身源码引入了 `zeno0`（C++20 前端/后端）尚不支持的新语法或新内建原语**，导致 `scripts/verify_bootstrap.sh --from-stage0` 冷启动第一步失败时，才需要做最小兼容补丁（或者优先避免在 `compiler/` 自身使用 `zeno0` 不支持的语法）。

## 4. 构建与验证（仅需复验冷启动时使用）

```sh
# 推荐：直接通过自举脚本验证冷启动全链路（支持无 CMake 环境，自动用 clang++ 并行编译）
scripts/verify_bootstrap.sh --from-stage0

# 仅在安装了 cmake 时可单独跑 Stage 0 C++ 组件测试
cmake -S archive/stage0 -B build/stage0 -DCMAKE_BUILD_TYPE=Release
cmake --build build/stage0 --parallel
ctest --test-dir build/stage0 --output-on-failure
```
