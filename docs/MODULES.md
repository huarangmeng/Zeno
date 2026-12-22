# 模块与名字解析

## 文件决定模块

```text
app/
  Zeno.toml
  Zeno.lock
  src/
    main.zn
    model/user.zn
    ui/theme.zn
    ui/button.zn
  tests/
  bench/
```

包名、目录、源码文件名和模块名都用小驼峰，扩展名固定为 `.zn`。文件名去掉扩展名就是模块名，不做任何大小写转换。解析 `use` 时逐段核对磁盘上的精确拼写，大小写不敏感的文件系统也要执行相同检查，只差大小写的两个文件名是错误。

| 包名 | 源文件 | 模块路径 |
| --- | --- | --- |
| `app` | `src/main.zn` | `app.main` |
| `app` | `src/ui/theme.zn` | `app.ui.theme` |
| `cryptoCore` | `src/keyStore/publicKey.zn` | `cryptoCore.keyStore.publicKey` |
| `std` | `src/io.zn` | `std.io` |

同包路径以本包名开头，外部路径以依赖键开头。`src/main.zn` 中的 `main` 是默认应用入口。库不需要入口，`src/lib.zn` 是约定文件。源码中不重复声明模块，模块级文档使用文件顶部的 `//!` 注释编写。

```zeno
use app.ui.theme.{ButtonState, ButtonStyle, Theme}

fun styleFor(theme: Theme, state: ButtonState) -> ButtonStyle {
    return theme.button[state]
}
```

对应定义见 [主题示例](../examples/theme.zn)。

- `use std.io` 绑定模块名 `io`。`use app.ui.theme.Theme` 只引入一个名字。成组导入仅绑定列出的项。不提供通配符、隐式再导出或运行时导入动作。
- 除固定预导入外，跨文件必须声明依赖。包内同名项不会加入未导入文件的候选集。导入冲突应拒绝，可只导入模块名后使用限定名。
- 顶层声明、字段、固有方法默认文件私有，`pkg` 允许同包文件显式导入或访问，`pub` 允许外部使用。具体成员可见性不得超出父项。接口方法继承接口可见性。公开签名、约束和契约不能泄露更窄可见性的名字。
- 普通函数在所属模块中按名称唯一，固有方法在接收者上按名称唯一。多个接口的同名方法需使用接口限定调用。接口默认方法属于接口，实现可以覆盖。每个具体类型和确定接口实参组合只能有一个适用实现，禁止重叠实现。实现所在包必须定义接口或目标类型。
- 先解析使用项、签名和实现索引，再按需检查函数体。文件依赖图必须无环，环诊断展示每条导入边。相互递归的声明可置于同一文件，效果按递归组求不动点。布局递归需要固定尺寸的间接存储边。
- `use` 只建立名字和接口依赖。添加未使用导出不应使无关函数体失效。名称解析记录实际依赖的项、可见性、实现选择和必要的负查找。
