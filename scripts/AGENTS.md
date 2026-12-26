# `scripts/` 构建与验收脚本

`scripts/` 提供仓库级的自动化入口，把构建工具、自举链和测试驱动串成可重复的验证流程。脚本只依赖标准工具与 Python 标准库；具体编译、检查和缓存逻辑由编译器本身完成。

## 各部分职责

- **日常自验证 `dev_verify.sh`**：复用本地种子快速构建独立 CLI（`packages/cli`，内含编译器内核），执行反向检查、编译器自测和可选的定向包测试/规格测试；`--with-runtime` 按依赖顺序先重建运行时归档再构建链接新运行时的 CLI，适合作为修改后的第一道反馈。
- **自举门禁 `verify_bootstrap.sh`**：从种子编译器出发重建运行时与后续各代编译器，验证运行时/编译器的字节级不动点、零 C++ 依赖和运行时 ABI，再通过全量规格、包测试、示例和构建流水线回归，最后发布引导产物。
- **验收驱动 `run_spec_tests.py`**：按 CLI 契约驱动任意一代编译器运行规格用例、原生包测试（含 `packages/cli` 与 `packages/bench`）和示例，汇总通过率，并可比较两代编译器的诊断输出。
- **构建流水线回归 `test_build_pipeline.py`**：验证真实项目的增量编译、构建复用、公开接口摘要、对象/查询缓存和失败路径；它覆盖的是编译器驱动的端到端行为，而不是语言语法本身。
- **编译遥测**：分阶段耗时与计数器由编译器原生采集并落盘，脚本只负责触发或读取。

已有兼容编译器时，标准库局部改动直接按[测试指南](../docs/reference/TESTING.md)运行相关用例，无需先构建编译器。

## 设计原则

- 脚本保持薄，产品行为由编译器和库决定；测试逻辑不搬进 shell/Python 里。
- 所有脚本支持 `--help` 查看参数；默认使用临时或 `out/`/`build/` 下的缓存，避免污染工作区。
- 完整自举验证以确定性为前提，脚本发现和排序必须稳定；跨代对比只比较可复现的输出。

具体流程见 [reference/TESTING.md](../docs/reference/TESTING.md)、[reference/CLI_CONTRACT.md](../docs/reference/CLI_CONTRACT.md) 与 [reference/PERFORMANCE.md](../docs/reference/PERFORMANCE.md)。
