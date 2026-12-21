# Zeno v0.2 语言规范

Zeno 以函数为独立检查单元。给定参数、返回类型、契约和直接使用的声明摘要，编译器可以检查函数体。运行时按需链接，无强制 GC、全局执行器、异常错误流或模块初始化代码。

## 1. 文件和代码风格

```zeno
use std.io

fun main() {
    io.println("Hello, Zeno!")
}
```

- 文件扩展名为 `.zn`，UTF-8 编码，四空格缩进，换行结束语句。包名、模块名、目录、函数、参数、字段、变量和常量用小驼峰（lowerCamelCase），如 `cryptoCore`、`removePrefix`、`lightTheme`。源码文件名、类型、接口、枚举成员和注解用大驼峰（UpperCamelCase），如 `RemovePrefix.zn`、`ButtonState`、`Hovered`、`@NoAlloc`。缩写作为单词处理，如 `readU16Le`。外部 ABI 符号保留原拼写。
- 文件路径决定模块。默认文件私有，`pkg` 允许包内导入，`pub` 允许对外导入。每个源码依赖有明确 `use`，基础类型及固定预导入项见 [标准库](STDLIB.md)。
- 文档注释描述意图，注解每行一个写在整个声明上方，签名给出输入和输出。普通函数可省略注解。实现、声明和调用只有一套访问标记。
- 普通函数名在同一作用域唯一。返回类型只做结果检查。类型推断限于函数内，参数和非 Unit 返回类型必须显式给出。省略返回类型表示 `Unit`。详见 [语法](GRAMMAR.md) 和 [模块](MODULES.md)。

## 2. 值、绑定和数值

```zeno
pub copy struct Point {
    pub x: I32
    pub y: I32
}

pub fun translate(mut point: Point, offset: Point) {
    point.x += offset.x
    point.y += offset.y
}
```

`let` 初始化后不能改写，`var` 可以改写。延迟初始化需要显式类型和逐路径证明。`const` 保存编译期值，`static` 具有地址身份且初值可静态物化。只有标有 `@Const` 的函数或指定内建操作可以在必需的编译期上下文中求值，见 [编译期规则](COMPTIME.md)。

基础类型包括 `Bool`、`Char`、`I8/I16/I32/I64/ISize`、`U8/U16/U32/U64/USize`、`F32/F64`、`Unit`、`Never`。`Char` 表示 Unicode 标量值。`Never` 表示没有正常返回路径。无上下文的整数和浮点字面量分别默认为 `I32` 和 `F64`。有上下文的字面量须在范围内，变量不做隐式数值转换。

普通整数加减乘按位宽回绕，除零、有符号最小值除以负一和非法移位须检查。必需常量求值中确定的溢出或非法操作报错。`as` 只允许无损转换，窄化使用 `U8.fromChecked(n)`、`U8.truncate(n)` 或 `U8.saturate(n)` 明确策略。

结构体和枚举默认拥有值。`copy` 要求所有组成部分可按值复制且没有自定义销毁。深拷贝用 `clone()`。`..base` 作为聚合初始化的首项填充未给出的字段，显式项按书写顺序求值。消费具名非 Copy 基值写 `..move base`，只允许可安全拆分的类型，未取出的资源按原销毁规则清理。

## 3. 访问和所有权

```zeno
pub struct Packet {
    pub bytes: Buffer
}

pub fun wrap(move bytes: Buffer) -> Packet {
    return Packet { bytes: move bytes }
}

@From(packet)
pub fun payload(packet: Packet) -> Bytes {
    return packet.bytes.view()
}
```

| 声明 | 调用 | 含义 |
| --- | --- | --- |
| `value: T` | `inspect(value)` | 临时只读，非 Copy 资源仍由调用者拥有 |
| `mut value: T` | `edit(mut value)` | 临时唯一可写，调用者保留所有权 |
| `move value: T` | `save(move value)` | 所有权交付，被消费的非 Copy 位置失效 |

消费临时值和复制 Copy 值可省略标记。消费具名非 Copy 值时，绑定、赋值、参数、返回、字段、枚举载荷和闭包捕获都要显式 `move`。新构造的临时值可直接交付。`mut self` 和 `move self` 对应 `mut receiver.method()` 和 `move receiver.method()`。具体的最后使用点、重新初始化、RAII、视图、`@From` 与信任边界见 [安全规范](SAFETY.md)。

## 4. 控制流、错误和清理

```zeno
pub copy enum ParseError {
    Empty
    InvalidDigit
}

pub fun digit(byte: U8) -> Result<U8, ParseError> {
    if byte < 48 || byte > 57 {
        return Err(ParseError.InvalidDigit)
    }
    return Ok(byte - 48)
}

pub fun firstDigit(data: Bytes) -> Result<U8, ParseError> {
    let byte = data.get(0).okOr(ParseError.Empty)?
    let value = digit(byte)?
    return Ok(value)
}
```

- `if` 和 `while` 的条件必须是 Bool。`for item in items` 只读遍历，`for mut item in mut items` 取得不重叠的可写访问，`for move item in move items` 消费容器。`0..n` 左闭右开，`0..=n` 包含右端点。
- `match` 按顺序匹配且必须穷尽。默认只读绑定，`match move value` 显式消费，所有可达分支须产生相容类型。`if value is Pattern` 和 `while value is Pattern` 的绑定仅在匹配成功的分支有效。
- 后缀 `?` 对临时 `Result<T, E>` 取成功载荷或提前返回 `Err`，对 `Option<T>` 取值或提前返回 `None`。操作数只求值一次。若消费一个命名的非 Copy 结果，写 `(move response)?`。错误类型不同要先显式 `mapErr`，跨容器使用 `okOr` 等 API。
- `return`、失败传播、`break`、`continue` 逐作用域清理已初始化且未转移的值。`panic`、OOM 和可恢复失败分开处理，终止进程的策略不承诺运行清理。见 [Manifest](MANIFEST.md)。

## 5. 接口、泛型和调用

```zeno
pub interface Writer {
    @IO
    fun write(mut self, data: Bytes) -> Result<USize, WriteError>
}

pub copy enum WriteError {
    Closed
}

pub fun send<W: Writer>(mut out: W, data: Bytes) -> Result<USize, WriteError> {
    return mut out.write(data)
}

pub fun relay(mut out: dyn Writer, data: Bytes) -> Result<USize, WriteError> {
    return mut out.write(data)
}
```

`interface` 定义约束。`impl Writer for File` 声明实现，`impl File` 声明固有方法。`Self` 指当前具体类型。实现遵守接口每个方法的访问、效果和来源承诺。接口名只用于约束、组合、实现或显式 `dyn`。静态返回使用具体类型或签名中有名的类型参数。

- `W: Writer` 要求静态派发。多处复用 `W` 表示同一类型。泛型定义只使用约束授予的能力。多个能力可写作 `F: OnceFn<T> + Send`，也可组合成命名接口。`const N: USize` 表示常量参数。
- `dyn Writer` 是非拥有接口视图，通常为数据地址与接口表地址。`Box<dyn Writer>` 独占拥有，`Shared<dyn Writer>` 引用计数共享。转换为借用接口不分配。动态方法只允许 `self` 或 `mut self`、固定 ABI、无方法泛型、接收者之外不依赖具体 `Self`。
- 闭包用 `|x| x + 1` 或 `move |x| { ... }`。默认按实际使用借用，移动捕获显式。`Fn`、`MutFn`、`OnceFn` 分别表示可读、可写和消费调用能力。非逃逸闭包不分配，逃逸须有明确的拥有者。并发调用另受 [并发规则](CONCURRENCY.md) 约束。

## 6. 可验证的行为

```zeno
@Pure
@Requires(min <= max)
@Ensures(result >= min && result <= max)
pub fun clamp(value: I32, min: I32, max: I32) -> I32 {
    if value < min {
        return min
    }
    if value > max {
        return max
    }
    return value
}

example clamp {
    clamp(-1, 0, 10) == 0
    clamp(5, 0, 10) == 5
    clamp(12, 0, 10) == 10
}
```

`example` 在测试中执行。`???` 和 `??name` 表达尚待实现的表达式，只允许开发工具保留为未完成状态。注解语义、契约检查成本、局部上下文、效果摘要和 API 差异规则见 [契约与工具](CONTRACTS.md)。

## 7. 原生边界

自动布局按目标决定，协议与 C 互操作使用显式 [布局](LAYOUT.md)。`@Export` 和 `@Abi` 控制 [外部 ABI](FFI.md)。裸指针、外部调用、硬件访问和内联汇编要求经授权的 `trust` 边界。仅使用可达能力，没有隐式模块初始化、反射注册、后台线程或无条件运行时依赖。
