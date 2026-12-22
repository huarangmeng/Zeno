# Zeno

Zeno 是一门面向原生程序的系统语言。**v0.3 设计已冻结，源码前端待实现。** 一个函数的声明、直接依赖和可执行示例，构成人和 AI 实现它所需的基本上下文。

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

## 当前能运行什么

CMake 构建 `zeno-stage0-core` 静态库、`zeno` 驱动、运行时及组件测试。需要 C++20、CMake 3.25+ 和 Threads。运行全部测试还需要 Clang 22，可通过 `-DZENO_LLVM_CLANG=/path/to/clang` 选择。

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

`zeno` 当前可执行 `manifest-check` 与 `package-check`（`Zeno.toml`/`Zeno.lock` 校验、本地工作区与包图解析）；`check`/`build`/`test`/`api` 已接入入口、包图加载与后端 LLVM/clang 链接调用框架，源码前端尚未接入。`lib/zeno` 是内建声明，`examples` 和 `tests/spec` 是新前端的输入样本。

跨代规格与示例看板可直接运行：

```sh
python3 scripts/run_spec_tests.py --compiler build/zeno
python3 scripts/run_spec_tests.py --compiler build/zeno \
  --category manifest-pass --category manifest-fail --category package-fail
scripts/verify_bootstrap.sh --zeno0 build/zeno
```

`lib/zeno` 的 SHA-256、`Char`/数值解析、Text 检索与 `MutSlice.sort`、`PathBuf` 等无 OS 依赖逻辑已用纯 Zeno 实现，对应 `tests/spec/compile-pass/stdlib*.zn` 会在前端接入后随统一驱动一起验收。
