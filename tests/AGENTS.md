# `tests/` AI 指南（规格测试集与运行时 ABI 烟雾测试）

`tests/` 包含两套互相独立但均被自举门禁强制执行的验收测试：
1. `tests/spec/`：语言语义、诊断、清单、包图、布局与增量编译规格测试（共 **261 项**，配合 `package-tests` 5 项与 `examples/` 18 项合计 **284 项**，由 `scripts/run_spec_tests.py` 驱动）。
2. `tests/runtime/`：纯 Zeno 运行时静态库（`libzeno-runtime*.a`）的符号导出门禁与 C++20 ABI 烟雾测试（由 `tests/runtime/run_smoke.sh` 驱动）。

包级测试现已迁移至与 `src/` 同级的 `tests/` 目录，由 `zeno test <pkg>` 作为独立黑盒测试包 `tests` 自动发现（仅可访问目标包 `pub` 接口）：
- `lib/zeno/core/tests/`：`arenaAllocator.zn`、`charParse.zn`、`encoding.zn`、`format.zn`、`globalAllocator.zn`、`hashAlgorithms.zn`、`json.zn`、`memoryLayout.zn`、`optionResult.zn`、`sha256.zn`、`sliceSort.zn`、`textSlice.zn`（`stdlib*.zn` 拆分迁入；`hashAlgorithms.zn` 另覆盖浮点/Unit 的 `Hash` 语义）。
- `lib/zeno/alloc/tests/`：`box.zn`、`boxAllocator.zn`、`containers.zn`、`customFormat.zn`、`format.zn`、`interior.zn`、`json.zn`、`map.zn`、`optionResult.zn`、`packedOwnership.zn`、`pageAllocator.zn`、`set.zn`、`shared.zn`、`sharedAllocator.zn`、`string.zn`、`tableLimits.zn`、`vec.zn`（`map.zn`/`vec.zn` 另覆盖 Map 位置遍历、负零键查找与 VecIntoIter 所有权转移）。
- `lib/zeno/std/tests/`：`buffered.zn`、`cancellation.zn`、`environment.zn`、`floatParsing.zn`、`fsWalkTemp.zn`、`hostFiles.zn`、`json.zn`、`pathBuf.zn`、`sync.zn`、`task.zn`、`test.zn`（`std.test` 断言框架自身黑盒测试）、`timeProcess.zn`。
- `lib/zeno/runtime/tests/`：`allocator.zn`（堆与页分配、对齐、零尺寸、扩容成功与失败后的内容）、`hostRuntime.zn`（宿主时间）、`ownershipOrder.zn`（集合析构顺序）。
- `compiler/`：保留 `src/` 内的白盒 `example` 单测；新增跨模块黑盒测试可置于 `compiler/tests/`。

原 `tests/spec/compile-pass` 中偏标准库行为的 `vecIntoIter.zn`、`mapPositionIteration.zn`、`floatHash.zn` 已迁入上述 `alloc/tests/{vec,map}.zn` 与 `core/tests/hashAlgorithms.zn`；语言语义、契约、派生与工具链契约用例保留在 `tests/spec/`。

`zeno test` 的单元测试框架口径见 [docs/TESTING.md](../docs/TESTING.md) 与 [docs/CLI_CONTRACT.md](../docs/CLI_CONTRACT.md)：
- `example` + `expect` 是零依赖主测试形式；黑盒测试（`tests/**/*.zn`）自动获得隐式 `std` 别名，可使用 `std.test` 的 `assertEq`/`assertNe`/`assertTrue`/`assertFalse`/`assertApproxEq`/`fail`。freestanding 的 `core`/`alloc` 源码白盒 `example` 不导入 `std.test`。
- 测试顺序固定为 `(modulePath, exampleName)` 字典序；支持 `--filter`（子串）、`--exact`（全名）、`--list`（只走前端列出测试名）与 `--report-json <path>`（`schemaVersion: 1` 报告）。
- 测试 harness 缓存在 `<buildRoot>/test/<pkg>.harness[.exe]` 与 `.tests` 清单；快照命中时直接执行缓存二进制（零解析/检查/后端/链接任务）。失败/panic 后驱动从下一条测试续跑并汇总全部失败，失败块含 `replay: zeno test <pkg> --exact <fullName>`。

## 1. `tests/spec/` 分类与用例写法

| 目录 | 数量 | 调用子命令 | 判定规则与标记语法 |
| --- | --- | --- | --- |
| `spec/compile-pass/*.zn` | 67 | `zeno test --diagnostic-format json` | 退出码 `0`、零 error 诊断、所有 `example` 中 `expect` 通过 |
| `spec/compile-fail/*.zn` | 115 | `zeno check --diagnostic-format json` | 退出码 `1`；每个 `// expected-error[E....]` 必须匹配**同文件、同行、同错误码**的 JSON 诊断，且**禁止**用 staged 诊断通过 |
| `spec/panic/*.zn` | 14 |
| `spec/manifest-pass/*.toml` | 3 | `zeno manifest-check --diagnostic-format json` | 退出码 `0`、零 error 诊断 |
| `spec/manifest-fail/*.toml` | 19 | `zeno manifest-check --diagnostic-format json` | 退出码 `1`；匹配 `# expected-error[E....]` 或 `# expected-error: ...` 同行诊断 |
| `spec/package-fail/<case>/` | 6 | `zeno package-check --diagnostic-format json` | 退出码 `1`；扫描目录内 `Zeno.toml`/`Zeno.lock` 的 `# expected-error[...]` 标记（离线测试，不访问网络） |
| `spec/codegen-pass/<case>/*.toml` | 1 | `zeno layout-check --format json` | 校验 `[expect.layout].contains` 与 `[expect.mir].forbid` |
| `spec/codegen-fail/<case>/*.toml` | 1 | `zeno layout-check --format json` | 退出码 `1`；校验 `[expect].error`、`[badLayout].contains` 与 `# expected-error` |
| `spec/incremental-pass/<case>/*.toml` | 5 | `zeno incremental-check --format json` | 校验 `[expect]` 中的 `recheck`/`recodegen`/`invalidateDownstream`/`keepValid`/`diagnosticOrderStable`/`reason` |
| `spec/incremental-fail/<case>/*.toml` | 2 | `zeno incremental-check --format json` | 退出码 `1`；校验错误诊断匹配 `# expected-error` 文本 |
| `spec/context-query/<case>/` | 18 | `zeno context` / `zeno check` | 按目录内 `case.json` 的步骤执行（`args`/`expectExit`/`json`/`expect`/`listContains`/`textContains`/`unchanged`），校验查询事实、草稿隔离与退出码 |
| `spec/patch-preview/<case>/` | 10 | `zeno preview` | 按目录内 `case.json` 步骤执行，校验补丁预检、API/影响面、草稿隔离、`E0312` 与 `--run-affected` 结果 |
| 包级 `tests/`（`package-tests`） | 5 包 | `zeno test <pkg> --diagnostic-format json` | `compiler`/`runtime`/`core`/`alloc`/`std` 均退出码 `0`、零 error 诊断（同时覆盖 `src/` 白盒 `example` 与同级 `tests/` 黑盒测试） |

新增 `tests/spec/` 用例注意：
- `spec/panic/*.zn` 构建并运行独立程序；用 `// expected-panic: 消息` 同时校验失败退出和 stderr 中的诊断文本。
- 单文件 `.zn` 默认在隔离 hosted 模块中运行，自动加载 `core`/`alloc`/`std`，文件名需使用小驼峰（如 `myFeature.zn`）。
- 不要在 `tests/spec/package-fail/<case>/` 子目录中放入无关文档文件，因为驱动会扫描 `<case>/` 内全部文件提取 `expected-error` 标记。
- `context-query` 与 `patch-preview` 用例目录包含 `case.json`，可用 `{case}` 占位符引用当前夹具目录；`unchanged` 列出的文件在步骤前后必须保持字节不变。
- 所有 `tests/spec/` 用例在 `zeno2` 与 `zeno3` 间的 JSON 诊断 stdout 必须**字节级完全一致**。
- 包级黑盒测试（`lib/zeno/*/tests/`）统一采用 `expect` + `std.test` 混合断言：相等/不等值比较用 `assertEq`/`assertNe`，复杂布尔条件保留 `expect`；`runtime` 位于 `std` 依赖之下，其黑盒测试只使用 `expect`；新增基础库覆盖位于 `core/tests/format.zn`、`core/tests/optionResult.zn`、`alloc/tests/format.zn` 与 `std/tests/test.zn`。

## 2. `tests/runtime/` ABI 门禁与头文件机制

| 文件 | 职责 |
| --- | --- |
| `runtime/run_smoke.sh` | 校验目标 `.a`：(1) `nm` 绝不含 `zeno_*` 旧符号；(2) 完整导出预期 `runtime.<mod>.<name>`；(3) 编译运行 `smoke`/`task_sync_smoke`/`host_os_smoke`（POSIX 额外运行 clock/io fault smoke）；Windows 运行 `smoke`/`task_sync_smoke`/`host_os_windows_smoke` |
| `runtime/include/*.h` | C ABI 头文件（`zeno_runtime.h`、`sync.h`、`task.h`、`host_os.h`），通过 `ZENO_RUNTIME_ASM("runtime.<mod>.<name>")` 将 C 接口名重定向到纯 Zeno 真实链接符号 |
| `runtime/smoke.cpp` | 从 C++ 调用五个分配器导出函数，校验堆与页分配 ABI；另验 panic/OOM 的子进程信号与基础线程调用 |
| `runtime/task_sync_smoke.cpp` | `Mutex`/`Condvar`/`Once`/`AtomicU64` 与任务调度器（固定 worker 池、挂起/唤醒、等待者注册、取消与引用计数生命周期）并发测试 |
| `runtime/host_os_smoke.cpp` | POSIX 宿主测试：`io`/`fs`（含 `writeAtomic`、symlink `lstat`、`readDir` 字典序）/`env`/`proc`/`time` |
| `runtime/host_os_windows_smoke.cpp` | Windows 宿主测试（Win32 实现）：`io`/`fs`/`env`/`proc`/`time` |

## 3. 常用运行命令

```sh
# 运行全量规格 + 包级测试 + 示例（284/284）
python3 scripts/run_spec_tests.py --compiler out/bootstrap/zeno

# 只运行包级测试或按分类与关键词过滤
python3 scripts/run_spec_tests.py --compiler out/bootstrap/zeno --category package-tests
python3 scripts/run_spec_tests.py --compiler out/bootstrap/zeno --category compile-fail --filter view
out/bootstrap/zeno test lib/zeno/core

# 运行运行时符号校验 + C++ ABI 烟雾测试
tests/runtime/run_smoke.sh out/bootstrap/libzeno-runtime.a
```
