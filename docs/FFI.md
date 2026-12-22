# 原生边界与 C ABI

## 导入与导出

```zeno
use core.ffi.CConstPointer

@May(IO)
pub trust extern "C" fun readByte(data: CConstPointer<U8>) -> U8

@Export("zenoAdd")
@Abi(C)
pub fun add(left: I32, right: I32) -> I32 {
    return left + right
}
```

`trust extern "C"` 为无函数体的外部声明，调用需要 `trust` 块与 `ffi` 授权。构造、偏移或解引用裸指针还需相应内存权限。安全包装负责证明生存期、长度、非空、对齐、别名、同步和释放责任。外部声明没有 `@May(...)` 时计入未知效果，未知不能满足任何硬约束。`@May(...)` 是需要审计的人工承诺。

`@Export` 固定外部符号，必须是已定义的非泛型公开函数，重名报错。`@Abi(C)` 指定目标原生 C 约定。导出同时给出名字和约定，内部链接身份仍可区分实现和包装。外部符号与参数布局变化必须进入 API 差异。禁止异常或 panic 展开穿过外部边界。

- 直接 C ABI 接受目标支持的标量、`Unit` 返回、`CPointer<T>`、`CConstPointer<T>`、内联字段 `CArray<T, N>` 与兼容的 `@Layout(C)` 记录。C 回调使用函数类型 `CFunction<fun(I32) -> I32>` 等固定签名，不能捕获环境。整数宽度和有符号性由目标决定。
- 拒绝自动布局、未经约定的变体、资源拥有者、视图类型、借用返回模式、借用接口表、泛型参数、捕获闭包和异步状态机。资源跨界需约定不透明句柄、唯一释放函数、线程与错误规则。字符编码、空终止和长度须明确区分。
- C 头文件生成器保留外部名字和来源，显式引入 `core.ffi` 类型，输出声明上方的布局注解和无函数体的外部函数。无法准确表达的位域、联合、调用约定或预处理结果必须诊断，不能按本机猜测布局。

## 目标平台

支持的目标三元组为 `aarch64-apple-darwin`、`x86_64-unknown-linux-gnu`、`x86_64-pc-windows-gnu` 与 `x86_64-pc-windows-msvc`；默认宿主三元组由清单 `[target] triple` 或环境变量 `ZENO_HOST_TRIPLE` 指定。平台差异声明使用 `@Os(Darwin, Linux, Windows)`（见 [注解与契约](CONTRACTS.md)）在名字解析前过滤，不匹配目标的声明不会进入符号表或生成代码。Windows 目标遵循 Win64 C ABI 与 `.exe` 产物后缀，运行时直接调用 Win32 API。

## 显式桥接

```zeno
@Export("zenoFirst")
@Abi(BridgeC)
pub fun first(data: Bytes) -> Option<U8> {
    return data.get(0)
}
```

桥接入口把标量切片和 `Text` 输入拆成指针与目标 `size_t` 长度。文本长度按字节计，输入须满足 UTF-8 有效性。可写切片还要求独占。调用约定必须记录有效区间、空输入、对齐和实际来源。返回视图保留 `from` 限制，不能引用包装层临时值。

标量可直接返回。`Option<T>` 和 `Result<T, E>` 对可桥接的简单载荷使用输出结构，首项为一个字节的标记，1 表示 Some 或 Ok，0 表示 None 或 Err。其后依次放置成功载荷与适用的错误载荷。只初始化活跃载荷，调用者必须按标记读取。输出位置由调用者提供，必须可写且足够大并正确对齐。禁止复制原生枚举内部布局作为 C 编码。

生成的桥接代码也要验证边界和效果，不因导出自动授予原生调用权限。需用 C 侧编译和实际调用验证头文件、符号、布局、参数顺序和错误路径。
