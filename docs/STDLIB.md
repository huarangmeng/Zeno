# 核心库和 API 设计

## 可见性与成本

`core` 提供不依赖操作系统和堆的值、操作与接口。`alloc` 提供拥有容器，`std` 提供宿主 IO、同步和调度。内建声明见 [lib/zeno](../lib/zeno)。可见类型不自动带入实现代码或运行时。`std` 仅对 hosted 开放。

固定预导入包括基础类型、`Copy`、`Send`、`Sync`、调用能力 `Fn`、`MutFn`、`OnceFn`、`Option`、`Some`、`None`、`Result`、`Ok`、`Err`、`Array`、`Table`、`Slice`、`Text`、`Bytes`、`panic`。提供 `alloc` 的目标另有 `String`、`Vec`、`Buffer`、`Box` 和 `Shared`。其他名字显式 `use`。预导入是编译器解析的固定身份，内建声明之间无需互相导入这些项。

| 数据 | 短期访问 | 可增长拥有者 | 固定存储 |
| --- | --- | --- | --- |
| 元素 | `Slice<T>` | `Vec<T>` | `Array<T, N>` |
| 字节 | `Bytes` 即 `Slice<U8>` | `Buffer` 即 `Vec<U8>` | `Array<U8, N>` |
| UTF-8 | `Text` | `String` | 只读字符串字面量提供静态存储 |
| 状态到值 | `table[state]` | `Map<K, V>` 用于开放键集 | `Table<K, V>` 用于封闭键集 |

- `.len` 和 `.capacity` 是只读属性。切片长度用元素计，文本长度用字节计，类型均为 `USize`。`view()` 借用已有存储。`Text.drop(n)` 从字节偏移开始取后缀，要求不越界且落在字符边界。`startsWith(prefix)` 成功能证明 `prefix.len` 满足两项条件。
- `get(i)` 对 Copy 元素返回 `Option<T>`。索引默认借用，越界 panic。已证明长度时 `Bytes.readU16Le(i)` 与 `readU16Be(i)` 可无检查地读取两个字节，不要求自然对齐。`Array` 字面量从预期元素类型和元素数获得类型。
- 拥有容器默认唯一，扩容会失效所有指向该存储的视图。`pop`、`removeAt` 和 `replaceAt` 转交所有权。`Map.insert` 消费键和值并交回被替换的值。查找不能移出存放的非 Copy 元素。`clone` 仅在可复制或有相应显式克隆实现时可用。
- 分配构造器的 `In` 形式接收分配器，保存释放所需的身份和区域信息。默认分配关闭时须使用显式形式。容量乘法和增长检查溢出。`tryReserve` 失败保留原内容并返回 `AllocError`，普通分配失败按 [清单](MANIFEST.md) 处置。
- `Box` 独占一个对象，`Shared` 显式克隆共享。原子计数的最后一次释放只销毁一次对象。共享不隐含可写。所有权规则见 [安全](SAFETY.md)。

## 主题 API

[Theme.zn](../examples/Theme.zn) 完整定义了按钮的四种状态、浅色主题和品牌主题。在应用中将该文件放在 `src/ui/Theme.zn`，调用者只依赖主题、状态和查询函数。

```zeno
use app.ui.theme.{brandTheme, ButtonState, styleFor}

fun pressedColor() -> U32 {
    return styleFor(brandTheme, ButtonState.Pressed).background
}
```

`Table<K, V>` 的键限定为无载荷枚举，按声明顺序内联存放每个成员对应的一个值。构造时从预期类型确定枚举，键写成员短名。没有基值时每个成员恰好出现一次。`..base` 先提供全部默认值，覆盖项不能重复，未知键和缺项均报错。增加枚举成员需复查所有穷尽构造与匹配。合法键查询无需哈希、堆分配或失败分支。`V` 可复制时表可复制。

主题由调用者传入。示例使用 `U32` 保存 RGB 颜色，`U16` 保存圆角。品牌主题只改三个背景色，禁用样式及圆角继承默认值。常量构造在编译期完成，运行期切换主题只需换传入的值。组件也能在局部传入独立主题，无需全局可变注册表。

## 内建声明约定

内建包由发行清单固定身份。无函数体的声明、空的不透明类型和能力实现由编译器或运行时提供，不能通过用户包名伪造。`Option<T>`、`Result<T, E>` 和 `Array<T, N>` 的复制能力分别由全部载荷或元素决定。`Slice` 和 `Text` 的复制保留来源，不能复制唯一写权限。`Fn<A, R>`、`MutFn<A, R>`、`OnceFn<A, R>` 以最后一个类型表示返回值，零参写 `OnceFn<R>`。闭包是否可跨线程单独验证。
