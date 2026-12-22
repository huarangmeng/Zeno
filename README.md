# Zeno

Zeno 是一门面向原生程序的系统语言，**现已完成 100% 零 C++ 完全自举（纯 Zeno 编译器 + 纯 Zeno 运行时双不动点通过）**。一个函数的声明、直接依赖和可执行示例，构成人和 AI 实现它所需的基本上下文。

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
| 冻结范围和验收 | [设计决策](docs/DESIGN_AUDIT.md) · [测试计划](docs/TESTING.md) |
| 代码风格和语法 | [语言规范](docs/SPEC.md) · [语法](docs/GRAMMAR.md) · [源码示例](examples) |
| 契约与 AI 辅助开发 | [注解、占位符和工具协议](docs/CONTRACTS.md) · [所有权与来源证明](docs/SAFETY.md) |
| API 设计 | [核心库与主题示例](docs/STDLIB.md) · [并发](docs/CONCURRENCY.md) |
| 工程组织 | [模块](docs/MODULES.md) · [Manifest](docs/MANIFEST.md) · [包与锁文件](docs/PACKAGE.md) |
| 编译时间、磁盘和运行成本 | [增量编译与缓存](docs/COMPILATION.md) · [编译期求值](docs/COMPTIME.md) · [性能验收](docs/PERFORMANCE.md) |
| 原生实现 | [IR](docs/IR.md) · [布局](docs/LAYOUT.md) · [外部 ABI](docs/FFI.md) · [自举路线](docs/BOOTSTRAP.md) · [多人自举协作方案](docs/SELF_HOSTING.md) · [CLI 契约](docs/CLI_CONTRACT.md) |

## 目录结构

| 目录 | 说明 |
| --- | --- |
| `compiler/` | 纯 Zeno 自举编译器（包名 `zeno`，56 个 `.zn` 文件、46,204 行），直出文本 LLVM IR 并调用 `clang` 链接 |
| `runtime/` | 纯 Zeno 宿主运行时（包名 `zenoRuntime`，14 个 `.zn` 文件、9,649 行，导出 106 个 `runtime.<mod>.<name>` 符号，零 C++ 依赖） |
| `lib/zeno/` | 内建标准库（`core` / `alloc` / `std`） |
| `tests/` | `tests/spec/` 规格测试集与 `tests/runtime/` 运行时 ABI 烟雾测试 |
| `examples/` | 可执行语言示例 |
| `archive/stage0/` | 封存的 C++20 Stage 0 冷启动种子（仅供无预编译种子时冷启动，日常开发与自举产物零依赖） |

## 构建与自举验证

一键运行零 C++ 双不动点自举验证（默认优先复用本地种子编译器；无本地种子或传入 `--from-stage0` 时自动从 `archive/stage0/` 冷启动，无需 CMake，只需 `clang` / `clang++` 与 Python 3）：

```sh
# 完整冷启动 + 运行时/编译器双不动点 + 零 C++ 依赖检查 + 4/4 运行时测试 + 84/84 规格与示例回归
scripts/verify_bootstrap.sh --from-stage0

# 已有零 C++ 种子编译器时，直接纯 Zeno 自举复验
scripts/verify_bootstrap.sh --seed out/bootstrap/zeno2 --seed-runtime out/bootstrap/libzeno-runtime2.a

# 单独运行全量规格与示例看板（84/84 = 100%）
ZENO_RUNTIME_LIB=out/bootstrap/libzeno-runtime2.a \
  python3 scripts/run_spec_tests.py --compiler out/bootstrap/zeno2
```
