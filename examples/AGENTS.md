# `examples/` AI 指南（可执行语言示例）

`examples/` 存放 18 个展示 Zeno 核心特性的独立 `.zn` 示例。所有文件均纳入 `scripts/run_spec_tests.py` 的 `examples` 分类（计入 246/246 全量回归门禁）。

## 示例目录索引

| 文件 | 演示的核心语言特性 | 包含 `example` 块 |
| --- | --- | --- |
| `hello.zn` | 最小入口 `main()` + `std.io.println`（测试驱动额外以 Dev 和 Release 两次 `build` 并执行二进制，核对 stdout 一致） | 无（由 `main` 验证） |
| `interpolation.zn` | 字符串插值 `{expr}` 与最小 `main()` 输出 | 无（由 `main` 验证） |
| `contextQuery.zn` | 语义查询示例：长度检查后可查询表达式类型、可用变量与证明事实 | `headerWord` |
| `removePrefix.zn` | `@Pure @NoAlloc @NoPanic`、`-> Text from text`、`startsWith` 后置条件证明 `dropFirst` 边界安全 | `removePrefix` |
| `lexer.zn` | `pub view struct Lexer` 视图结构体继承输入来源，持有词元视图同时推进解析 | `countWords` |
| `theme.zn` | 封闭键枚举 `ButtonState` + 穷尽 `Table<K, V>` 继承覆盖 + 编译期常量主题 | `styleFor` |
| `genericWriter.zn` | 泛型接口静态派发、透明效果结算与错误类型 | `writeTwice` |
| `resultAndClosure.zn` | `Result`、`?` 错误传播与 `ErrorFrom`、闭包显式捕获列表 | `demo` |
| `raiiBuffer.zn` | `ArenaAllocator`/`ArenaRef` 区域视图规则与确定性 RAII 清理 | `demo` |
| `fileDestroy.zn` | 自定义 `destroy` 与 `std.os` 资源句柄确定性关闭 | 无 |
| `threadMove.zn` | `std.thread.Thread` + `move` 跨线程所有权转移 | 运行 `spawn`/`join` 示例 |
| `taskRuntime.zn` | 执行器根入口、`spawn`/`offload`、`Scope` 与会话取消 | 运行 `Executor.withWorkerCount`/`run`/`spawn`/`offload`/`Scope`/`cancelRemaining` |
| `asyncRead.zn` | `async`/`await` 缓冲区所有权流转（避免跨 `await` 持有局部视图） | 类型检查通过并可生成代码 |
| `bridgeExport.zn` | 计划中的 C 包装导出 | 类型检查通过，代码生成报告 E9007 |
| `derivedDebug.zn` | 计划中的自动派生调试输出 | 类型检查通过，代码生成报告 E9008 |
| `derivedClone.zn` | 派生 `Clone` 复制拥有型字段 | `editADuplicate` |
| `mapIteration.zn` | 按位置读取 `Map`，借用并原地更新值 | `updateInventory` |
| `vecConsumption.zn` | 从向量转移拥有型元素，提前退出时清理剩余元素 | `takeFirstFromVector` |

## 运行与修改约束

- 运行全部示例回归：
  ```sh
  python3 scripts/run_spec_tests.py --compiler out/bootstrap/zeno --category examples
  ```
- 修改 `hello.zn` 中的 `io.println("...")` 字面量时注意：`run_spec_tests.py::hello_expected_stdout` 会正则提取该字符串作为 Dev/Release 二进制运行的期望 stdout。
- 保持示例文件名严格为小驼峰（`.zn`），单文件可在无 `Zeno.toml` 情况下直接执行 `zeno test examples/<name>.zn`。
