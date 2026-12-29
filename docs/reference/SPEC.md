# Zeno v0.3 语言规范

Zeno 以函数为独立检查单元。给定参数、返回类型及其来源、契约和直接使用的声明摘要，编译器可以检查函数体。运行时按需链接，无强制 GC、全局执行器、异常错误流或模块初始化代码。

## 1. 文件和代码风格

```zeno
use std.io

fun main() {
    io.println("Hello, Zeno!")
}
```

- 文件扩展名为 `.zn`，UTF-8 编码，四空格缩进，换行结束语句。包名、模块名、目录、源码文件名、函数、参数、字段、变量和常量用小驼峰（lowerCamelCase），如 `cryptoCore`、`removePrefix.zn`、`lightTheme`。类型、接口、枚举成员和注解用大驼峰（UpperCamelCase），如 `ButtonState`、`Hovered`、`@NoAlloc`。缩写作为单词处理，如 `readU16Le`。外部 ABI 符号保留原拼写。除 `self` 与 `Self` 外，保留关键字可作为 `fun` 声明名与 `.` 后的成员名；变量、参数、字段、类型和模式绑定等普通标识符位置仍不能使用保留关键字。
- 文件名去掉扩展名即模块名。默认文件私有，`pkg` 允许包内导入，`pub` 允许对外导入。每个源码依赖有明确 `use`，基础类型及固定预导入项见 [标准库](STDLIB.md)。
- 文档注释描述意图，支持 Markdown 与 `[Symbol]` 符号引用：`//!` 写在文件顶部记录模块说明（位于 `use` 与声明之前），`///` 写在声明或成员（含结构体字段、枚举成员、接口成员与实现成员）最上方并位于注解之前；普通备注使用 `//`（含 `////` 及以上）或可嵌套的 `/* ... */`。注解写在整个声明上方，可一行一个，也可同行并列。签名给出输入、输出和返回来源。普通函数可省略注解。
- 普通函数名在同一作用域唯一。类型推断限于函数内，参数和非 Unit 返回类型必须显式给出。省略返回类型表示 `Unit`。宿主应用入口函数（默认为 `main.main`）允许声明为 `fun main()`（正常返回退出码 0）或 `fun main() -> I32`（显式退出码），命令行参数经 `std.env.args()` 读取。详见 [语法](GRAMMAR.md) 和 [模块](MODULES.md)。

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

`let` 绑定深不可变：初始化后不能改写，也不能对它或它的任何部分取 `mut` 访问。`var` 可以改写和取 `mut` 访问。延迟初始化需要显式类型和逐路径证明。`const` 保存编译期值，`static` 具有地址身份且初值可静态物化。只有 `const fun` 或指定内建操作可以在必需的编译期上下文中求值，见 [编译期规则](COMPTIME.md)。

基础类型包括 `Bool`、`Char`、`I8/I16/I32/I64/ISize`、`U8/U16/U32/U64/USize`、`F32/F64`、`Unit`、`Never`。`Char` 表示 Unicode 标量值。字节字面量 `b'...'` 的类型为 `U8`，允许单个 ASCII 字符以及 `\n`、`\r`、`\t`、`\0`、`\'`、`\"`、`\\`、`\xHH`（两位十六进制）转义，可用于表达式、`match` 模式（含范围模式 `b'0'..=b'9'`）、`const` 与常量泛型实参。`Never` 表示没有正常返回路径。无上下文的整数和浮点字面量分别默认为 `I32` 和 `F64`；无上下文时可用 `f32` 后缀选择 `F32`。浮点字面量直接舍入到目标精度，正好居中时取偶数，舍入为无穷时报告错误。有上下文的字面量须在范围内，变量不做隐式数值转换。

整数 `+`、`-`、`*`、一元负号、除法、取余和移位默认检查：溢出、除零、有符号最小值除以负一和非法移位进入 panic，Debug 与 Release 行为一致。需要按位宽回绕时写 `+%`、`-%`、`*%`（及对应的 `+%=` 等），饱和运算用 `saturatingAdd` 等方法，带结果检查用 `checkedAdd` 等返回 `Option` 的方法。必需常量求值中确定的溢出报错。`@NoPanic` 函数里的普通算术须能按 [事实系统](CONTRACTS.md) 证明不溢出，否则改用回绕或显式检查的形式。`as` 只允许无损转换，窄化使用 `U8.fromChecked(n)`、`U8.truncate(n)` 或 `U8.saturate(n)` 明确策略。

结构体和枚举默认拥有值。`copy` 要求所有组成部分可按值复制且没有自定义销毁，`MutSlice<T>`、`mut view struct` 和带自定义销毁的视图不可复制。深拷贝用 `clone()`。`..base` 作为聚合初始化的首项填充未给出的字段，显式项按书写顺序求值。消费具名非 Copy 基值写 `..move base`，只允许可安全拆分的类型，未取出的资源按原销毁规则清理。临时值活到所在语句结束。

## 3. 访问、所有权和视图

```zeno
pub struct Packet {
    pub header: U32
    pub bytes: Buffer
}

pub fun wrap(move bytes: Buffer) -> Packet {
    return Packet { header: 0, bytes: move bytes }
}

pub fun payload(packet: Packet) -> Bytes from packet.bytes {
    return packet.bytes.view()
}
```

| 声明 | 调用 | 含义 |
| --- | --- | --- |
| `value: T` | `inspect(value)` | 临时只读，非 Copy 资源仍由调用者拥有 |
| `mut value: T` | `edit(mut value)` | 临时唯一可写，调用者保留所有权 |
| `move value: T` | `save(move value)` | 所有权交付，被消费的非 Copy 位置失效 |

调用处的 `mut` 和 `move` 只能作用于位置表达式（变量、字段、下标及其投影），不能作用于调用结果。消费临时值、把临时值交给 `mut` 参数和复制 Copy 值可省略标记，临时值活到所在语句结束。消费具名非 Copy 值时，绑定、赋值、参数、返回、字段、枚举载荷和闭包捕获都要显式 `move`。新构造的临时值可直接交付。

方法接收者的访问方式由方法签名决定：`self` 和 `mut self` 在调用处不标记，`writer.write(data)` 按签名取得只读或唯一可写访问；`move self` 的调用写作 `(move handle).join()`，使消费在源码中可见。对 `let` 绑定调用 `mut self` 方法是错误。

类型分为**可逸出类型**和**视图类型**。`Text`、`Slice<T>`、`MutSlice<T>`、借用捕获的闭包、`view struct`、`mut view struct`、内建守卫视图（如 `MutexGuard<T>`、`Scope<T>`）以及实参中含视图的泛型实例都是视图。视图只能放进视图：可以作为局部值、参数、返回值、视图结构体字段和视图泛型的元素，不能进入可逸出类型的字段、`static`、独立线程或独立任务。可逸出类型自动满足标记约束 `Escapable`。返回视图的函数用 `from` 声明来源，未写时按签名取默认来源。

不引入单值借用类型。函数与方法可在顶层返回位通过显式 `from` 直接返回借用位置：`-> T from ...` 返回只读借用位置，`-> mut T from ...` 返回唯一可写借用位置（仅允许顶层返回位，不能放入 `Option`、`Vec` 或结构体字段）。接收 `-> T from ...` 时，`let` 绑定对非 `Copy` 类型为只读借用位置（对 `Copy` 类型按值复制并立即解除借用）；接收 `-> mut T from ...` 时，`var` 绑定为唯一可写借用位置（与 `mut` 参数语义一致，`x = newVal` 原地覆写目标槽位，不可改绑或消费）。内建单值容器 `Box<T>`、`Shared<T>`、`MutexGuard<T>` 的字段与借用接收者的方法自动投影到内部 `.value`，整体赋值与显式区分使用 `.value`。泛型载荷的方法可以由其声明的接口约束提供；投影不会消费载荷。来源的继承、重借用、守卫屏障、默认规则和验证步骤见 [安全规范](SAFETY.md)。

## 4. 控制流、错误和清理

```zeno
@Derive(Eq)
pub copy enum ParseError {
    Empty
    InvalidDigit
}

pub fun digit(byte: U8) -> Result<U8, ParseError> {
    if byte < 48 || byte > 57 {
        return Err(.InvalidDigit)
    }
    return Ok(byte - 48)
}

pub fun firstDigit(data: Bytes) -> Result<U8, ParseError> {
    let byte = data.get(0).okOr(ParseError.Empty)?
    let value = digit(byte)?
    return Ok(value)
}
```

- `if` 和 `while` 的条件必须是 Bool。`for pattern in items` 只读遍历，`for mut item in mut items` 取得不重叠的可写访问，`for move item in move items` 消费容器。内建容器支持直接位置或消费遍历，如 `for (key, value) in map`、`for (key, mut value) in mut map`。`0..n` 左闭右开，`0..=n` 包含右端点。`loop` 无条件循环，可用 `break value` 产生值。循环可以带标签 `'outer: for ...`，`break 'outer` 和 `continue 'outer` 指定目标。
- `match` 按顺序匹配且必须穷尽。分支可带守卫 `pattern if condition => ...`，守卫不参与穷尽判断。默认只读绑定，`match move value` 显式消费，所有可达分支须产生相容类型。`if value is Pattern` 和 `while value is Pattern` 的绑定仅在匹配成功的分支有效。
- 预期类型已知时，枚举成员可以写短名 `.Normal`，包括表达式、模式和 `Table` 键。`Some`、`None`、`Ok`、`Err` 是预导入名，无需前缀。
- 作为值的块（`if`、`match` 分支和闭包体）以最后一个不带后续语句的表达式为值。函数体必须用 `return` 返回非 Unit 值。闭包里的 `return` 只从该闭包返回。
- 后缀 `?` 对临时 `Result<T, E>` 取成功载荷或提前返回 `Err`，对 `Option<T>` 取值或提前返回 `None`。操作数只求值一次。若消费一个命名的非 Copy 结果，写 `(move response)?`。错误类型不同时，若函数的错误类型 `F` 实现 `ErrorFrom<E>`，`?` 调用 `F.fromError` 转换；否则报错并建议 `mapErr`。跨容器使用 `okOr` 等 API。
- `return`、失败传播、`break`、`continue` 逐作用域清理已初始化且未转移的值。`panic`、OOM 和可恢复失败分开处理，终止进程的策略不承诺运行清理。见 [Manifest](MANIFEST.md)。

## 5. 接口、泛型和调用

```zeno
pub interface Writer {
    @May(IO)
    fun write(mut self, data: Bytes) -> Result<USize, WriteError>
}

@Derive(Eq)
pub copy enum WriteError {
    Closed
}

pub fun send<W: Writer>(mut out: W, data: Bytes) -> Result<USize, WriteError> {
    return out.write(data)
}

pub fun relay(mut out: dyn Writer, data: Bytes) -> Result<USize, WriteError> {
    return out.write(data)
}
```

`interface` 定义约束，可以包含带默认实现的方法和关联类型 `type Item`。`impl Writer for File` 声明实现，`impl File` 声明固有方法。`Self` 指当前具体类型，`Self.Item` 与 `T.Item` 引用关联类型。实现遵守接口每个方法的访问、效果、来源和契约承诺。接口名只用于约束、组合、实现或显式 `dyn`。

省略记录字面量的类型实参时，可使用同一记录类型的预期类型。其余没有默认值的类型实参由字段或更新基值推断；无法确定类型时须显式写出实参。
常量实参也是类型的一部分：例如 `Tagged<3>` 与 `Tagged<4>` 是不同的类型，即使字段和布局相同。
常量字面量实参须匹配形参声明的类型；整数须落在该类型的范围内。当前显式常量实参支持字面量，也可写成 `Tag<{-128}>`；花括号内的普通常量运算尚未实现，编译器会报告 `E0803`。

- `W: Writer` 要求静态派发。多处复用 `W` 表示同一类型。泛型定义只使用约束授予的能力。多个约束写作 `F: OnceFn<fun() -> T> + Send`，效果约束 `NoAlloc`、`NoPanic`、`NoBlock`、`Pure` 也可作为约束出现。`const N: USize` 表示常量参数。类型参数可带默认值，如 `Vec<T, A: Allocator = GlobalAllocator>`。表达式中显式类型实参写作 `sizeOf::<T>()` 或 `Vec::<U8>.withCapacity(16)`。
- `dyn Writer` 是不定长接口类型，不作为独立按值变量或一般视图类型使用，仅允许出现在借用参数（`writer: dyn Writer`、`mut writer: dyn Writer`）、借用返回位（`-> [mut] dyn Writer from ...`）以及堆拥有者 `Box<dyn Writer>`、`Shared<dyn Writer>` 中。实参传给 `dyn` 参数时隐式转换，不分配。`Box<dyn Writer>` 和 `Shared<dyn Writer>` 装箱时要求具体类型满足 `Escapable`，因此自身可逸出。动态方法只允许 `self` 或 `mut self`、固定 ABI、无方法泛型、接收者之外不依赖具体 `Self`。
- 函数类型写作 `fun(T, mut U, move V) -> R`，参数访问方式属于类型。函数类型的返回值不能引用其参数，除非写出 `from`。`Fn<S>`、`MutFn<S>`、`OnceFn<S>` 以函数类型 `S` 为参数，分别表示闭包环境可被只读、可写或消费地调用，如 `F: MutFn<fun(mut T) -> R>`。
- 闭包写作 `|x| x + 1` 或 `|mut x: T| [move work, bias] { ... }`。参数可带 `mut` 或 `move`。可选的捕获列表逐个指定变量：`move name` 移动捕获，`name` 借用捕获。未列出的捕获按实际使用借用。借用捕获的闭包是视图。非逃逸闭包不分配，逃逸须有明确的拥有者。并发调用另受 [并发规则](CONCURRENCY.md) 约束。
- 运算符对应固定接口：`==`、`!=` 对应 `Eq`，`<`、`<=`、`>`、`>=` 对应 `Ord`，`+`、`-`、`*`、`/`、`%` 和一元 `-` 对应 `Add`、`Sub`、`Mul`、`Div`、`Rem`、`Neg`。位运算和回绕运算只用于内建整数，下标只用于内建容器。`@Derive(Eq, Ord, Hash, Clone, Debug)` 由编译器为结构体和枚举生成对应实现，只支持这一组固定接口，不提供通用宏。
- `Copy` 类型满足 `Clone`，无显式或派生实现时按值复制。派生的 `Clone` 逐字段克隆结构体、逐项克隆元组和数组，对枚举只克隆当前变体的载荷。字段的显式 `Clone` 实现优先于直接复制。非 `Copy` 字段必须有可用的 `Clone` 实现；带自定义析构器的类型必须显式实现 `Clone`，以决定如何复制自己管理的资源。

## 6. 字符串插值

基础类型、显式 `Debug` 实现以及 `@Derive(Debug)` 派生的结构体和枚举均可直接调用 `Debug.debug`（仅在无法解析 `FormatSink.writeText` 或无对应 `Debug` 实现时报告 `E9008`）。

```zeno
use std.io

fun report(name: Text, count: USize) {
    io.println("{name}: {count} items")
}
```

字符串字面量中的 `{expr}` 是编译期检查的插值，`{{` 和 `}}` 表示字面花括号。表达式限于路径、字段访问或无参方法调用。`{value}` 要求操作数实现 `Format`；`{value:debug}` 要求实现 `Debug`。未知格式说明或冒号后缺少格式说明均为错误。

普通文本字面量是 `Text`。含插值的字面量是实现 `Format` 的匿名视图，可以绑定为局部变量、传给泛型函数或重复写出。若某类型只在特定泛型约束下实现 `Format` 或 `Debug`，插值和显式格式化调用都在类型检查时验证这些约束；不满足时报 `E0601`。例如，只有在 `T: Format` 时才实现格式化的 `Wrap<T>`，不能仅凭外层类型名匹配就格式化其任意实例。

构造时从左到右对每个占位求值一次；静态已知可复制的值保留快照，视图保留原来源，其他值只读借用到模板最后一次使用。借用临时拥有者的模板只可在当前完整表达式内使用。

每次格式化按源码顺序向同一个 `FormatSink` 写入各段，首次错误即停止。模板自身不分配；操作数求值、格式化器和输出目标的效果照常计算。需要连续字节时用 `let owned = String.fromFormat(line)`，并在 `owned` 存活期间使用 `owned.view()`。只接受 `Text` 的参数不隐式物化模板；已有 `Text` 的内容也不会被重新解析为模板。

## 7. 可验证的行为

```zeno
@Pure
pub fun clamp(value: I32, min: I32, max: I32) -> I32
    requires min <= max
    ensures result >= min && result <= max
{
    if value < min {
        return min
    }
    if value > max {
        return max
    }
    return value
}

example clamp {
    expect clamp(-1, 0, 10) == 0
    expect clamp(5, 0, 10) == 5
    let high = clamp(12, 0, 10)
    expect high == 10
}
```

`example` 在测试中执行，块内可以写普通语句，`expect` 行是断言。`hole` 和 `hole(name)` 表达尚待实现的表达式，只允许开发工具保留为未完成状态。效果、注解语义、契约检查成本、事实系统、局部上下文和 API 摘要见 [契约与工具](CONTRACTS.md)。

## 8. 原生边界

自动布局按目标决定，协议与 C 互操作使用显式 [布局](LAYOUT.md)。`@Export` 和 `@Abi` 控制 [外部 ABI](FFI.md)。裸指针、外部调用、硬件访问和内联汇编要求经授权的 `trust` 边界。内部可变性只能通过编译器认识的 `Interior<T>` 实现。仅使用可达能力，没有隐式模块初始化、反射注册、后台线程或无条件运行时依赖。
