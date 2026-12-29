# Zeno

Zeno 是一门面向原生程序的系统编程语言。编译器和宿主运行时都用 Zeno 编写。

Zeno 的设计目标是把**函数接口变成完整且可机检的契约**：除了无 GC 的内存与并发安全外，调用者与 AI 仅凭函数声明、效果边界、行为契约和可执行示例就能判断资源归属、运行成本与合法前提，而不必通读实现。为守住低心智负担与确定性构建，Zeno 刻意不引入通用单值引用与生命周期参数、通用宏或地址固定（pinning），优先通过值语义、受限视图与函数级独立检查组织代码。

## 以函数为检查单元

函数签名说明谁能修改数据、谁接管资源、返回的视图依赖哪份存储。编译器依据函数声明和直接依赖的契约检查函数体，调用者无需追读实现就能了解这些约束。

```zeno
@Pure @NoAlloc @NoPanic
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

`from text` 表明结果借用原文的存储。编译器还会检查函数没有外部可观察的副作用、不分配堆内存、不会触发 panic。

前缀匹配时移除它，否则保留原文。这个行为由两条 `expect` 验证。如果把函数体改成一句 `return text`，上面的静态检查依然能通过，但第一条断言会失败。

## 整体架构

- **[自举编译器](docs/COMPILER_ARCHITECTURE.md)** 检查类型、所有权和契约，生成 LLVM IR，再由 `clang` 构建原生程序。增量编译按实际依赖复用检查结果和编译产物。
- **[标准库与运行时](docs/STDLIB.md)** 按能力分层。`core` 不依赖堆或操作系统，`alloc` 提供支持显式分配器的容器，`runtime` 封装宿主能力，`std` 提供文件、进程和并发等接口。运行时按需链接，无需垃圾回收器。
- **[开发工具](docs/reference/CLI_CONTRACT.md)** 复用编译器的语义分析，让人和 AI 可以在编辑位置查询可用接口与约束，预检改动并运行相关示例。

## 运行示例

从 [GitHub Releases](https://github.com/huarangmeng/Zeno/releases/latest) 下载适用于 macOS arm64 或 Linux x86_64 的 SDK，将解压后的 `bin` 目录加入 `PATH`。确保 `clang` 可用后，在仓库根目录运行以下命令。

```sh
zeno test examples/removePrefix.zn
mkdir -p out
zeno build examples/hello.zn -o out/hello
./out/hello
```

## 延伸阅读

- [系统设计总览](docs/README.md) · [规范与手册](docs/reference/README.md)
- [语言规范](docs/reference/SPEC.md) · [所有权与视图](docs/reference/SAFETY.md) · [契约与效果](docs/reference/CONTRACTS.md) · [更多示例](examples/)
- [增量编译](docs/reference/COMPILATION.md) · [自举与测试](docs/reference/TESTING.md) · [SDK 与编译包](docs/reference/COMPILED_PACKAGES.md)
- [形式化验证](docs/FORMAL_VERIFICATION.md) · [AI 友好度](docs/AI_UNDERSTANDING.md)（持续演进目标）
