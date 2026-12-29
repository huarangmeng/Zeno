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

`@Export` 固定外部符号，必须是已定义的非泛型公开函数，重名报错。仅写 `@Export` 仍使用 Zeno 调用约定；同时写 `@Abi(C)` 才指定目标原生 C 约定。内部链接身份仍可区分实现和包装。外部符号与参数布局变化必须进入 API 差异。禁止异常或 panic 展开穿过外部边界。

- 直接 C ABI 接受目标支持的标量、`Unit` 返回、`CPointer<T>` 和 `CConstPointer<T>`。C 回调使用 `CFunction<fun(I32) -> I32>` 等固定签名，不能捕获环境；其参数和返回也受直接 C ABI 限制。整数宽度和有符号性由目标决定。
- C ABI 的参数或返回值不能直接使用 Zeno 的 `fun(...)` 类型；跨边界传递回调时使用 `CFunction<S>`，其中 `S` 必须是函数签名。
- 将 Zeno 函数转换成 `CFunction` 时，直接使用具名函数，且签名必须匹配；不能用结构体字面量构造回调。存入变量的 Zeno 函数值和闭包使用带环境的调用约定；从 `CFunction` 转回 Zeno 函数值也需要包装函数。
- `CPointer<T>` 和 `CConstPointer<T>` 不能用结构体字面量构造。需要空指针时，使用 `core.raw.nullPtr<T>()` 或 `core.raw.nullConstPtr<T>()`。
- `@Layout(C)` 只约定记录的内存布局。目标相关的聚合值传参和返回尚未实现，直接按值跨界会报 `E0703`。请通过指针传递记录，或让 C 包装函数接收和写入输出指针。即使记录里只含整数或 `CArray`，也需要遵守此限制。
- 拒绝自动布局、未经约定的变体、资源拥有者、视图类型、借用返回模式、借用接口表、泛型参数、捕获闭包和异步状态机。资源跨界需约定不透明句柄、唯一释放函数、线程与错误规则。字符编码、空终止和长度须明确区分。
- C 头文件生成器保留外部名字和来源，显式引入 `core.ffi` 类型，输出声明上方的布局注解和无函数体的外部函数。无法准确表达的位域、联合、调用约定或预处理结果必须诊断，不能按本机猜测布局。

`CArray<T, N>` 可用作 C 记录的内联数组字段，要求元素与 C 布局兼容、长度为正的编译期整数。它使用与 `Array<T, N>` 相同的表示和操作。C 函数形参中的数组按 C 规则调整为指针，Zeno 外部声明应直接使用指针类型。`CStr`、`CHandle`、`CBuffer` 是预留类型，不能用结构体字面量构造，当前也没有标准库构造或资源管理接口。

`runtime` 是普通内建包，以 `@Abi(C)` 与 `@Export` 导出稳定的 `runtime.*` 符号，并由 `std` 通过常规 `use runtime.*` 调用；不存在内建库专用的内部 ABI 例外。普通包的 C 导入仍按本章的授权、布局与效果规则检查。

## 目标平台

支持的目标三元组为 `aarch64-apple-darwin`、`x86_64-unknown-linux-gnu`、`x86_64-pc-windows-gnu` 与 `x86_64-pc-windows-msvc`；默认宿主三元组由清单 `[target] triple` 或环境变量 `ZENO_HOST_TRIPLE` 指定。平台差异可通过文件级 `@!Os(...)`、条件 `@Os(...) use` 及顶层声明 `@Os(Darwin, Linux, Windows)`（见 [注解与契约](CONTRACTS.md)）在导入与名字解析前过滤，不匹配目标的模块、导入与声明不会进入符号表或生成代码。Windows 目标遵循 Win64 C ABI 与 `.exe` 产物后缀，运行时直接调用 Win32 API。

## 显式桥接（`@Abi(BridgeC)`）

`@Export("symbol") @Abi(BridgeC)` 用于已定义的非泛型公开导出函数，由编译器自动生成薄 `@Abi(C)` 包装函数（内部 Zeno 实现保留为 `__zeno_bridge_impl_<symbol>`，Zeno 侧直接调用不受影响）。外部 `extern` 导入不得使用 `@Abi(BridgeC)`（报 `E0703`）。

```zeno
@Export("zenoFirst")
@Abi(BridgeC)
pub fun first(data: Bytes) -> Option<U8> {
    return data.get(0)
}
```

- **输入参数**：标量与裸指针按直接 C ABI 传递；`Bytes`/`MutBytes`/`Slice<T>`/`MutSlice<T>`（`T` 为直接 C 标量或指针）与 `Text` 自动拆分为 `(const T* <name>_ptr, size_t <name>_len)`（可写切片为 `T*`）。包装层对非空长度的非空指针进行检查，并对 `Text` 执行完整 RFC 3629 UTF-8 校验，非法输入安全触发陷阱（`@llvm.trap()`）而不进入 Zeno 函数体。
- **返回类型**：`Unit`、直接 C 标量与裸指针直接按 C ABI 返回；可桥接的 `Option<T>` 与 `Result<T, E>` 通过调用方提供的尾部输出结构指针 `out` 返回，首字节为 1 字节标记（`1` 表示 `Some`/`Ok`，`0` 表示 `None`/`Err`），其后依次放置对应载荷字段，仅初始化活跃载荷，绝不直接拷贝 Zeno 内部枚举布局。
- **确定性 C 头文件生成**：`zeno build <path> --emit c-header -o <out.h>` 或 `zeno build <path> --c-header <out.h>` 为全部 `@Export` + `@Abi(C)` / `@Abi(BridgeC)` 导出函数生成带 header guard、`ZenoOption_*`/`ZenoResult_*` `typedef` 与按导出符号字典序排列的 C99 原型头文件。

生成的桥接代码仍遵守 Zeno 边界与效果规则，不因导出自动授予原生调用权限。端到端验证通过 `scripts/test_bridge_and_debug.py` 使用真实 `clang -std=c99 -Wall -Wextra -Werror` 编译 C 调用方并链接验证。
