# Zeno v0.2 语法

本文件给出手写解析器的语法骨架。`?`、`*`、`+` 在引号外表示可选、零次以上、一次以上。`list(X)` 表示逗号分隔且可带尾逗号的非空列表。签名、属性和表达式的语义限制见 [语言规范](SPEC.md) 与 [契约](CONTRACTS.md)。

## 1. 词法

```ebnf
ident     = [A-Za-z_][A-Za-z0-9_]* ;
integer   = decimal | hex | binary ;
literal   = integer | float | string | char | "true" | "false" ;
hole      = "???" | "??" ident ;
path      = ident ("." ident)* ;
```

单独的 `_` 是丢弃模式。标识符区分大小写。普通声明采用[驼峰命名](SPEC.md)，词法保留对外部符号原始拼写的支持。十六进制与二进制以 `0x` 和 `0b` 开头，数字之间可用下划线。数值可附小写类型后缀。字符串使用双引号，字符使用单引号，支持转义。`//` 至行末，`///` 为文档注释，`/* ... */` 为块注释。占位符按最长匹配，`??name` 中间不能有空格。

以换行或右花括号结束语句，文件尾也可结束声明。圆括号、方括号和类型参数列表内允许换行，二元运算符、逗号、点或返回箭头之后允许续行。语句之间不写分号。结构体字段、枚举成员和匹配分支可用换行或逗号分隔，初始化项用逗号分隔。注解独占一行，绑定到紧随的声明。

## 2. 声明和类型

```ebnf
file        = useDecl* item* ;
useDecl    = "use" path ("." "{" list(ident) "}")? ;
item        = annotation* visibility? (function | record | enumeration | interface
            | implementation | "type" ident generics? "=" type | constant
            | "static" ident ":" type "=" expression | foreign | composition)
            | "example" ident "{" expression+ "}" ;
visibility  = "pub" | "pkg" ;
annotation  = "@" ident ("(" list(expression) ")")? ;
composition = "annotation" ident "{" annotation+ "}" ;
signature   = "fun" ident generics? "(" list(param)? ")" ("->" type)? ;
function    = "async"? signature block ;
foreign     = "trust" "extern" string signature ;
param       = access? ("self" | ident ":" type) ;
access      = "mut" | "move" ;
generics    = "<" list(generic) ">" ;
generic     = ident (":" namedType ("+" namedType)*)? | "const" ident ":" type ;
type        = namedType | "dyn" namedType | "(" list(type)? ")" ;
namedType  = path ("<" list(argument) ">")? ;
argument    = type | literal | "{" expression "}" ;
record      = "copy"? "struct" ident generics? "{" field* "}" ;
field       = visibility? ident ":" type ;
enumeration = "copy"? "enum" ident generics? "{" variant* "}" ;
variant     = ident ("(" list(type) ")" | "{" field* "}")? ;
interface   = "interface" ident generics? (":" list(namedType))?
              "{" (annotation* signature)* "}" ;
implementation = "trust"? "impl" generics? namedType ("for" namedType)?
                 "{" (annotation* visibility? (function | constant)
                     | "destroy" block)* "}" ;
constant    = "const" ident (":" type)? "=" expression ;
```

`self` 只能为首参，`destroy` 仅用于固有实现。接口方法与外部声明不带函数体。编译器发行包中的内建声明还允许顶层函数及实现方法只给签名。`impl` 自身无可见性前缀。多个泛型约束用 `+` 表示同时满足。类型实参位置的标识符按声明的类型或常量形参解析。路径来自文件或显式导入。

## 3. 控制流和表达式

```ebnf
block       = "{" statement* "}" ;
statement   = binding | constant | "return" expression? | "break" | "continue"
            | "while" condition block | "for" access? ident "in" expression block
            | expression (assignOp expression)? ;
binding     = ("let" | "var") pattern (":" type)? ("=" expression)? ;
assignOp   = "=" | "+=" | "-=" | "*=" | "/=" | "%=" ;
condition   = expression ("is" pattern)? ;
pattern     = patternAtom ("|" patternAtom)* ;
patternAtom = "_" | literal ((".." | "..=") literal)? | "(" list(pattern) ")"
             | path ("(" list(pattern) ")" | "{" list(fieldPattern) "}")? ;
fieldPattern = ident (":" pattern)? ;
expression  = prefix (binaryOp prefix)* ;
prefix      = ("!" | "-" | "~" | "mut" | "move" | "await")* postfix ;
postfix     = atom (call | "." ident | "[" expression "]" | "?" | "as" type)* ;
call        = ("<" list(argument) ">")? "(" list(expression)? ")" ;
atom        = literal | path | path "<" list(argument) ">" "." ident | hole | "(" list(expression)? ")" | "[" list(expression)? "]"
            | namedType "{" initializer? "}" | closure | "trust" block
            | ifExpr
            | "match" expression "{" arm+ "}" ;
ifExpr     = "if" condition block ("else" (block | ifExpr))? ;
initializer = ".." expression ("," list(entry)?)? | list(entry) ;
entry       = ident (":" expression)? ;
arm         = pattern "=>" (expression | block) ;
closure     = "|" list(closureParam)? "|" (block | expression) ;
closureParam = ident (":" type)? ;
```

- `let`、`var` 无初始化时只允许有显式类型的简单名字。字段简写只在表达式与字段同名且无需消费具名资源时使用。
- `if`、`while`、`for`、`match` 头部的第一个未嵌套块开始控制体。条件中直接出现聚合构造时加括号。`else` 绑定最近的未结束条件。作为值的分支要求完整且类型相容。
- `mut receiver.method()` 和 `move receiver.method()` 的标记作用于方法接收者，紧接的 `?` 作用于方法结果。`move |x| ...` 表示移动捕获。`match move value` 消费被匹配的值。`||` 在闭包起始位置表示空参数列表。
- 尖括号仅在类型位置、构造、泛型类型的成员访问或显式类型实参调用时打开参数列表。嵌套泛型的连续右尖括号逐层关闭。
- 优先级从高到低依次为后缀、前缀、乘除余、加减、移位、按位与、异或、按位或、范围、关系、相等、逻辑与、逻辑或。`binaryOp` 对应 `* / %`、`+ -`、`<< >>`、`&`、`^`、`|`、`.. ..=`、`< <= > >=`、`== !=`、`&&`、`||`。比较和范围不可链式结合，其他二元运算左结合。逻辑运算短路。赋值只能作为语句。
- 源码位置使用 UTF-8 字节，错误恢复不能吞掉后续完整声明或为缺失表达式伪造已验证值。
