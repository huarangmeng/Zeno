# Zeno CLI 与跨代测试契约（Stage 0 / Stage 1 冻结接口）

本文是 `zeno0`（C++20 Stage 0）与 `zeno1`/`zeno2`（Zeno Stage 1）共同遵守的命令行、诊断流、退出码及规格测试协议。所有工作流（尤其是 WS-3、WS-5、WS-6、WS-8）以本文为唯一边界，确保任何一代编译器可无缝替换并通过同一套差分测试驱动验收。

---

## 1. 退出码约定

| 退出码 | 含义 | 说明 |
| --- | --- | --- |
| `0` | 成功 | 检查、构建、测试或摘要比对全部通过 |
| `1` | 源码/清单/测试失败 | 语法、语义、借用、契约、清单、包依赖、`Zeno.api` 不一致或 `expect` 断言失败 |
| `2` | CLI 用法错误 | 未知子命令、非法参数组合、缺失必需路径参数 |
| `3` | 编译器内部错误（ICE） | 验证器断言失败、外部工具异常崩溃等不可恢复故障 |

---

## 2. 子命令与参数契约

### 2.1 `zeno check`

检查单个 `.zn` 文件（按隔离 hosted 模块检查，适配 `tests/spec/compile-*`）或一个 Zeno 包/工作区：

```sh
zeno check <file.zn | dir> [--manifest <Zeno.toml>] [--diagnostic-format text|json] [--changed]
```

- 传入 `.zn` 文件时：将其视为单文件隔离模块（默认 hosted，自动挂接内建 `core`/`alloc`/`std`），不要求目录内存在 `Zeno.toml`。
- 传入目录或 `--manifest` 时：按 [MANIFEST.md](MANIFEST.md) 与 [PACKAGE.md](PACKAGE.md) 加载包图，并在存在 `Zeno.api` 时执行一致性比对（不一致报 `E0312`）。

### 2.2 `zeno build`

编译为目标产物或中间表示：

```sh
zeno build <file.zn | dir> [--manifest <Zeno.toml>] [--release] \
  [--emit llvm-ir|obj|bin] [-o <output-path>] \
  [--clang <clang-path>] [--diagnostic-format text|json]
```

- 默认 `--emit bin`（生成可执行文件或库产物）；
- `--emit llvm-ir` 输出确定性文本 `.ll`（三代不动点门禁 `zeno2 == zeno3` 直接比对 `.ll` 的 SHA-256）；
- Dev 默认使用 LLVM 低延迟配置（`-O0`）；`--release` 启用优化（`-O2`）；
- 编译器可通过 `--clang` 或环境变量 `ZENO_LLVM_CLANG` 指定 `clang` 路径。

### 2.3 `zeno test`

编译并执行 `example` 块中的 `expect` 断言：

```sh
zeno test <file.zn | dir> [--manifest <Zeno.toml>] [--filter <pattern>] [--affected] [--diagnostic-format text|json]
```

- 传入单文件 `.zn` 时：执行该文件内的所有 `example` 块。
- 传入包目录（或 `--manifest`）时：自动加载目标包 `src/` 中的 `example`（白盒单元测试），并递归发现与 `src/` 同级的 `tests/**/*.zn`（按独立黑盒测试包 `tests` 加载，仅可访问目标包 `pub` 接口，同目录内测试文件可通过 `use tests.<mod>` 复用辅助模块；`src/` 不能反向导入 `tests`）。不执行依赖包或无关内建包的 `example`。
- 对 `freestanding` / 非 hosted 目标配置的库包（如 `lib/zeno/core`、`lib/zeno/alloc`），`zeno test` 自动以宿主 hosted + abort 模式构建并执行测试 harness，同时 `zeno check` / `zeno build` 仍严格遵守清单原目标配置。
- `--filter <pattern>` 按 `<modulePath>.<exampleName>` 子串过滤待执行的测试；`--diagnostic-format text` 输出每个测试的执行结果与汇总，`--diagnostic-format json` 在全部通过时保持 stdout 为空。
- 任一 `expect` 断言失败返回退出码 `1`，通过测试标记精确报告失败 `example` 的名称、源码文件与行号以及终止信号/退出码。

### 2.4 `zeno manifest-check` 与 `zeno package-check`

专用于解耦验收 [tests/spec/manifest-*](../tests/spec) 与 [tests/spec/package-fail](../tests/spec/package-fail)，使 WS-3 在源码前端完成前即可独立闭环：

```sh
zeno manifest-check <path/to/Manifest.toml> [--diagnostic-format text|json]
zeno package-check <package-root-dir> [--frozen] [--diagnostic-format text|json]
```

- `manifest-check` 仅校验单个 TOML 清单的语法、字段、目标能力与授权策略，不读取源码；
- `package-check` 校验清单、本地依赖图、`Zeno.lock` 一致性与传递授权（远程未实现项报 `E9002`）。

### 2.5 `zeno api`

```sh
zeno api [--update | --check] [--manifest <Zeno.toml>] [--diagnostic-format text|json]
```

- `--update`：按确定性字典序重新生成 `Zeno.api`；
- `--check`（默认）：与已提交 `Zeno.api` 比对，有差异时以 `E0312` 退出码 `1` 失败。

---

## 3. 输出流与诊断 JSON Lines 契约

- **`--diagnostic-format text`（默认）**：
  - 人类可读诊断输出到 **`stderr`**；
  - 正常命令输出（如 `zeno api --update` 变更摘要、编译产物路径）输出到 `stdout`。
- **`--diagnostic-format json`**：
  - 每条诊断为单行 JSON 对象（JSON Lines），按 [COMPILATION.md](COMPILATION.md#L41-L65) 的 `schemaVersion: 1` 格式输出到 **`stdout`**；
  - 严格按 `(package, file, primarySpan.startByte, code)` 稳定排序；
  - 零诊断时 `stdout` 为空且退出码为 `0`；
  - `zeno0`、`zeno1`、`zeno2` 对同一输入在相同逻辑路径映射下产生的 JSON Lines 必须**逐字节一致**。

---

## 4. `tests/spec/` 样例格式与差分测试驱动契约

统一测试驱动 `scripts/run_spec_tests.py`（或等价脚本）以 `--compiler <path>` 驱动任意一代编译器，按目录分类验收：

| 目录 | 调用方式 | 期望行为 |
| --- | --- | --- |
| `tests/spec/compile-pass/*.zn` | `zeno test <file.zn> --diagnostic-format json` | 退出码 `0`、零错误诊断且所有 `example` 的 `expect` 通过 |
| `tests/spec/compile-fail/*.zn` | `zeno check <file.zn> --diagnostic-format json` | 退出码 `1`；每个含 `// expected-error[E....]` 的行必须匹配同文件同行同错误码的 JSON 诊断，不得以其他错误或 ICE 蒙混通过 |
| `tests/spec/manifest-pass/*.toml` | `zeno manifest-check <file.toml> --diagnostic-format json` | 退出码 `0`、零错误诊断 |
| `tests/spec/manifest-fail/*.toml` | `zeno manifest-check <file.toml> --diagnostic-format json` | 退出码 `1`；每个含 `# expected-error[E....]` 的行必须匹配同行同错误码的 JSON 诊断 |
| `tests/spec/package-fail/<case>/` | `zeno package-check <case-dir> --diagnostic-format json` | 退出码 `1`；匹配目录内 `Zeno.toml` 或 `Zeno.lock` 中 `# expected-error[E....]` 标记的错误码与行号 |
| `tests/spec/codegen-*`、`incremental-*` | 专用检查入口（M2–M4 接入） | 校验 TOML 内 `[expect.layout]`、`[expect.mir]`、`[expect]` 断言 |
| `examples/*.zn` | `zeno test <file.zn>`（`hello.zn` 额外执行 `zeno build` 并运行二进制核对 stdout） | 退出码 `0`、Dev 与 Release 行为一致 |

---

## 5. 三代不动点验证脚本契约（`scripts/verify_bootstrap.sh`）

M4 起作为 CI 硬门禁执行：

```sh
# 1. zeno0 -> zeno1
zeno0 build compiler/stage1 --release -o out/bootstrap/zeno1
# 2. zeno1 -> zeno2（同时发射确定性 .ll）
out/bootstrap/zeno1 build compiler/stage1 --release --emit llvm-ir -o out/bootstrap/stage2.ll
out/bootstrap/zeno1 build compiler/stage1 --release -o out/bootstrap/zeno2
# 3. zeno2 -> zeno3（同时发射确定性 .ll）
out/bootstrap/zeno2 build compiler/stage1 --release --emit llvm-ir -o out/bootstrap/stage3.ll
out/bootstrap/zeno2 build compiler/stage1 --release -o out/bootstrap/zeno3
# 4. 不动点门禁：stage2.ll 与 stage3.ll 必须字节级完全一致
cmp out/bootstrap/stage2.ll out/bootstrap/stage3.ll
```

此外分别用 `zeno0`、`zeno1`、`zeno2` 运行 `tests/spec/`，确认三代 JSON 诊断输出完全一致。
