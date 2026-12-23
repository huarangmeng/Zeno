# `tests/` AI 指南（规格测试集与运行时 ABI 烟雾测试）

`tests/` 包含两套互相独立但均被自举门禁强制执行的验收测试：
1. `tests/spec/`：语言语义、诊断、清单、包图、布局与增量编译规格测试（共 **74 项**，配合 `package-tests` 5 项与 `examples/` 10 项合计 **89 项**，由 `scripts/run_spec_tests.py` 驱动）。
2. `tests/runtime/`：纯 Zeno 运行时静态库（`libzeno-runtime*.a`）的 **86 符号导出门禁**与 **4 套 C++20 ABI 烟雾测试**（由 `tests/runtime/run_smoke.sh` 驱动）。

包级测试现已迁移至与 `src/` 同级的 `tests/` 目录，由 `zeno test <pkg>` 作为独立黑盒测试包 `tests` 自动发现（仅可访问目标包 `pub` 接口）：
- `lib/zeno/core/tests/`：`charParse.zn`、`sha256.zn`、`textSlice.zn`、`sliceSort.zn`（原 `tests/spec/compile-pass/stdlib*.zn` 拆分迁入）。
- `lib/zeno/alloc/tests/`：`vec.zn`、`string.zn`、`map.zn`、`set.zn`。
- `lib/zeno/std/tests/`：`pathBuf.zn`、`timeProcess.zn`、`buffered.zn`。
- `runtime/tests/`：`hostRuntime.zn`（分配器对齐/realloc 与宿主时间黑盒测试）。
- `compiler/`：保留 `src/` 内的 46 项白盒 `example` 单测；新增跨模块黑盒测试可置于 `compiler/tests/`。

## 1. `tests/spec/` 分类与用例写法

| 目录 | 数量 | 调用子命令 | 判定规则与标记语法 |
| --- | --- | --- | --- |
| `spec/compile-pass/*.zn` | 14 | `zeno test --diagnostic-format json` | 退出码 `0`、零 error 诊断、所有 `example` 中 `expect` 通过 |
| `spec/compile-fail/*.zn` | 23 | `zeno check --diagnostic-format json` | 退出码 `1`；每个 `// expected-error[E....]` 必须匹配**同文件、同行、同错误码**的 JSON 诊断，且**禁止**用 staged 诊断（`E9001`–`E9003`）通过 |
| `spec/manifest-pass/*.toml` | 3 | `zeno manifest-check --diagnostic-format json` | 退出码 `0`、零 error 诊断 |
| `spec/manifest-fail/*.toml` | 19 | `zeno manifest-check --diagnostic-format json` | 退出码 `1`；匹配 `# expected-error[E....]` 或 `# expected-error: ...` 同行诊断 |
| `spec/package-fail/<case>/` | 6 | `zeno package-check --diagnostic-format json` | 退出码 `1`；扫描目录内 `Zeno.toml`/`Zeno.lock` 的 `# expected-error[...]` 标记（离线测试，不访问网络） |
| `spec/codegen-pass/<case>/*.toml` | 1 | `zeno layout-check --format json` | 校验 `[expect.layout].contains` 与 `[expect.mir].forbid` |
| `spec/codegen-fail/<case>/*.toml` | 1 | `zeno layout-check --format json` | 退出码 `1`；校验 `[expect].error`、`[badLayout].contains` 与 `# expected-error` |
| `spec/incremental-pass/<case>/*.toml` | 5 | `zeno incremental-check --format json` | 校验 `[expect]` 中的 `recheck`/`recodegen`/`invalidateDownstream`/`keepValid`/`diagnosticOrderStable`/`reason` |
| `spec/incremental-fail/<case>/*.toml` | 2 | `zeno incremental-check --format json` | 退出码 `1`；校验错误诊断匹配 `# expected-error` 文本 |
| 包级 `tests/`（`package-tests`） | 5 包 | `zeno test <pkg> --diagnostic-format json` | `compiler`/`runtime`/`core`/`alloc`/`std` 均退出码 `0`、零 error 诊断（同时覆盖 `src/` 白盒 `example` 与同级 `tests/` 黑盒测试） |

新增 `tests/spec/` 用例注意：
- `spec/panic/*.zn` 构建并运行独立程序；用 `// expected-panic: 消息` 同时校验失败退出和 stderr 中的诊断文本。
- 单文件 `.zn` 默认在隔离 hosted 模块中运行，自动加载 `core`/`alloc`/`std`，文件名需使用小驼峰（如 `myFeature.zn`）。
- 不要在 `tests/spec/package-fail/<case>/` 子目录中放入无关文档文件，因为驱动会扫描 `<case>/` 内全部文件提取 `expected-error` 标记。
- 所有 `tests/spec/` 用例在 `zeno2` 与 `zeno3` 间的 JSON 诊断 stdout 必须**字节级完全一致**。

## 2. `tests/runtime/` ABI 门禁与头文件机制

| 文件 | 职责 |
| --- | --- |
| `runtime/run_smoke.sh` | 校验目标 `.a`：(1) `nm` 绝不含 `zeno_*` 旧符号；(2) 完整导出 86/86 `runtime.<mod>.<name>`；(3) POSIX 用 `-UNDEBUG -Wall -Wextra -Wpedantic -Werror -pthread` 编译运行 4 套测试；Windows（MSYS2/MinGW）编译运行 `smoke`/`collections_smoke`/`task_sync_smoke`/`host_os_windows_smoke` |
| `runtime/include/*.h` | C ABI 头文件（`zeno_runtime.h`、`collections.h`、`sync.h`、`task.h`、`host_os.h`），通过 `ZENO_RUNTIME_ASM("runtime.<mod>.<name>")` 将 C 接口名重定向到纯 Zeno 真实链接符号 |
| `runtime/smoke.cpp` | 分配器（含超对齐/realloc/零尺寸）、panic/OOM（含子进程 abort 与 trap 信号校验）与基础线程测试 |
| `runtime/collections_smoke.cpp` | `Vec`/`Box` 底层字节存储、OOM 恢复与自定义分配器回调测试（`String`/`Map`/`Set` 已为纯 Zeno 标准库实现） |
| `runtime/task_sync_smoke.cpp` | `Mutex`/`Condvar`/`Once`/`AtomicU64` 与 `Task`（join/timeout/cancel/detach）并发测试 |
| `runtime/host_os_smoke.cpp` | POSIX 宿主测试：`io`/`fs`（含 `writeAtomic`、symlink `lstat`、`readDir` 字典序）/`env`/`proc`/`time` |
| `runtime/host_os_windows_smoke.cpp` | Windows 宿主测试（Win32 实现）：`io`/`fs`/`env`/`proc`/`time` |

## 3. 常用运行命令

```sh
# 运行全量规格 + 包级测试 + 示例（89/89）
python3 scripts/run_spec_tests.py --compiler out/bootstrap/zeno

# 只运行包级测试或按分类与关键词过滤
python3 scripts/run_spec_tests.py --compiler out/bootstrap/zeno --category package-tests
python3 scripts/run_spec_tests.py --compiler out/bootstrap/zeno --category compile-fail --filter view
out/bootstrap/zeno test lib/zeno/core

# 运行运行时 86 符号校验 + 4/4 C++ ABI 烟雾测试
tests/runtime/run_smoke.sh out/bootstrap/libzeno-runtime.a
```
