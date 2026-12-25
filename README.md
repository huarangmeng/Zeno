# Zeno

Zeno 是一门面向原生程序的系统语言，采用纯 Zeno 编写的编译器与宿主运行时。一个函数的声明、直接依赖和可执行示例，构成人和 AI 实现它所需的基本上下文。

```zeno
@Pure @NoAlloc
pub fun removePrefix(text: Text, prefix: Text) -> Text from text {
    if text.startsWith(prefix) {
        return text.dropFirst(prefix.len())
    }
    return text
}

example removePrefix {
    expect removePrefix("Hello Zeno", "Hello ") == "Zeno"
    expect removePrefix("Zeno", "Hello ") == "Zeno"
}
```

`from text` 写在签名里，表示返回的视图只引用 `text` 的底层存储，`prefix` 可以先失效。不写 `from` 时，来源只按签名取默认值，不读函数体。编译器验证每条返回路径，`startsWith` 的后置条件证明 `dropFirst` 不越界，调用者只需读取声明。

## 阅读顺序

| 关注点 | 入口 |
| --- | --- |
| 编译器怎样工作 | [编译器架构：流水线、增量复用与并行调度](docs/COMPILER_ARCHITECTURE.md) |
| 冻结范围和验收 | [设计决策](docs/DESIGN_AUDIT.md) · [测试计划](docs/TESTING.md) |
| 代码风格和语法 | [语言规范](docs/SPEC.md) · [语法](docs/GRAMMAR.md) · [源码示例](examples) |
| 编译器怎样证明程序性质 | [形式化验证总体设计](docs/FORMAL_VERIFICATION.md) · [现行契约与事实系统](docs/CONTRACTS.md) · [所有权与来源](docs/SAFETY.md) |
| AI 怎样理解需求并正确修改代码 | [AI 友好度总体设计](docs/AI_UNDERSTANDING.md) · [交付路线](docs/ai/ROADMAP.md) · [评测设计](docs/ai/EVALUATION.md) · [已发布的查询与预检协议](docs/CLI_CONTRACT.md) |
| API 设计 | [核心库与主题示例](docs/STDLIB.md) · [并发](docs/CONCURRENCY.md) |
| 工程组织 | [模块](docs/MODULES.md) · [Manifest](docs/MANIFEST.md) · [包与锁文件](docs/PACKAGE.md) |
| 编译时间、磁盘和运行成本 | [增量编译与缓存](docs/COMPILATION.md) · [编译期求值](docs/COMPTIME.md) · [性能验收](docs/PERFORMANCE.md) |
| 原生实现 | [IR](docs/IR.md) · [布局](docs/LAYOUT.md) · [外部 ABI](docs/FFI.md) · [CLI 契约](docs/CLI_CONTRACT.md) |

## 目录结构

| 目录 | 说明 |
| --- | --- |
| `compiler/` | 自举编译器（包名 `zeno`），按需将类型化程序降级为 MIR，发射文本 LLVM IR 并调用 clang 构建原生产物 |
| `lib/zeno/runtime/` | 宿主运行时（内建包 `runtime`，含 `sys/` 适配层） |
| `lib/zeno/` | 内建库分层（`core` / `runtime` / `alloc` / `std`） |
| `tests/` | `tests/spec/` 规格测试集与 `tests/runtime/` 运行时 ABI 烟雾测试；各包同级 `tests/` 存放包级黑盒测试 |
| `examples/` | 可执行语言示例 |

## 构建与验证

只需 `clang` 与 Python 3（无需 CMake）：

```sh
# 标准库日常修改：复用已有编译器，只跑相关模块（此例为流式 JSON）
out/dev/zeno test lib/zeno/std --filter tests.json.

# 编译器日常自验证（单趟构建 + 反向 check + 编译器自测）
scripts/dev_verify.sh

# 完整双不动点与全量回归验证（产出 out/bootstrap/{zeno,libzeno-runtime.a,libzeno-runtime.bc}）
scripts/verify_bootstrap.sh

# 验收通过后把当前成品刷新为本地种子（~/.zeno/bootstrap/）
scripts/verify_bootstrap.sh --install-seed

# 生成可搬迁的本机 SDK；打包时自动验证移除标准库源码后的首次构建
python3 scripts/toolchain_sdk.py pack --compiler out/bootstrap/zeno --dest out/host-sdk
out/host-sdk/bin/zeno build examples/hello.zn -o out/hello

# 将自己的库发布成可搬迁的编译包（Python 3.11+）
out/host-sdk/bin/zeno-package --project path/to/myLib --dest vendor/myLib.zpkg

# 全新环境无本地种子时，显式指定已有纯 Zeno 种子与运行时目录
scripts/verify_bootstrap.sh --seed /path/to/zeno --seed-runtime-dir /path/to/runtime-dir --install-seed

# 单独运行全量规格、包级测试与示例
python3 scripts/run_spec_tests.py --compiler out/bootstrap/zeno
```

macOS 上验证脚本会把进程栈的软限制提高到已有硬限制。直接用未优化的编译器检查或构建较大包时，若遇到栈耗尽，可先在当前 shell 运行 `ulimit -S -s "$(ulimit -H -s)"`。

从 [GitHub Release](https://github.com/huarangmeng/Zeno/releases/latest) 获取 macOS arm64 或 Linux x86_64 的完整 SDK；Windows GNU 资产是原生自举种子。CI 每个验证通过的 `master` 提交会覆盖滚动种子 Release `sdk-seed` 的资产与 `SHA256SUMS`，需要固定历史版本时使用 `--tag sdk-<完整提交 SHA>`。CI 和无本地种子的新工作区共用下载入口：`python3 scripts/fetch_sdk_seed.py out/seed-bootstrap`。

SDK 含按目标分发的四个标准包、Dev/Release 对象与运行时。打包及使用时可通过 `ZENO_LLVM_CLANG` 指定同一个 clang，以命中代码变体。两种冷构建的复测命令和格式边界见[可发布编译包](docs/COMPILED_PACKAGES.md)。
