# Zeno v0.3 语法

本文件给出手写解析器的语法骨架。`?`、`*`、`+` 在引号外表示可选、零次以上、一次以上。`list(X)` 表示逗号分隔且可带尾逗号的非空列表。签名、属性和表达式的语义限制见 [语言规范](SPEC.md) 与 [契约](CONTRACTS.md)。

## 1. 词法

```ebnf
ident     = [A-Za-z_][A-Za-z0-9_]* ;
keyword   = 除 self、Self 外的保留关键字 ;
memberName = ident | keyword ;
label     = "'" ident ;
integer   = decimal | hex | binary ;
literal   = integer | float | string | char | byte | "true" | "false" ;
path      = ident ("." ident)* ;
```

单独的 `_` 是丢弃模式。标识符区分大小写。[命名规则](SPEC.md) 是语法的一部分：类型、接口、枚举成员和注解以大写字母开头，其余名字以小写字母开头，外部符号的原始拼写只出现在字符串和 `trust extern` 声明中。十六进制与二进制以 `0x` 和 `0b` 开头，数字之间可用下划线。数值可附小写类型后缀。字符串使用双引号，字符使用单引号，字节字面量写作 `b'...'`（类型为 `U8`，内容须为单个 ASCII 字符或 `\n`/`\r`/`\t`/`\0`/`\'`/`\"`/`\\`/`\xHH` 转义），支持转义。字符串中的 `{expr}` 是插值，`{{` 与 `}}` 表示字面花括号。`'` 后紧跟标识符且不以 `'` 闭合时是循环标签。`//`（含四个及以上 `/`）至行末为普通行注释，`///`（后不紧跟 `/`）至行末为声明文档注释，`//!` 至行末为模块文档注释，`/* ... */` 为可嵌套块注释（其中的换行仍计入行尾）。文档注释去掉三字节前缀及至多一个前导 ASCII 空格后保存为文本行。

保留关键字为 `fun`、`let`、`var`、`const`、`static`、`struct`、`enum`、`interface`、`impl`、`type`、`use`、`pub`、`pkg`、`dyn`、`mut`、`move`、`self`、`Self`、`if`、`else`、`match`、`while`、`for`、`in`、`loop`、`break`、`continue`、`return`、`is`、`as`、`trust`、`extern`、`async`、`await`、`destroy`、`example`、`annotation`、`hole`。`from`、`view`、`expect`、`copy`、`benchmark` 以及形式化验证子句关键字 `requires`、`ensures`、`writes`、`decreases`、`invariant`、`spec`、`lemma`、`forall`、`exists`、`assume`、`by` 均为上下文关键字，不占用普通标识符命名空间：`from` 只在返回类型之后，`view` 只在 `struct` 之前，`expect` 只在 `example` 块的语句开头，`copy` 只在 `struct` 或 `enum` 声明前作为修饰符，`benchmark` 仅在顶层声明且紧跟标识符与参数列表时开始基准声明；契约子句与 `spec`/`lemma` 仅在签名后、循环头后、结构体/枚举成员或证明语句位置生效。因此 `String.from(text)`、`benchmark.net` 与普通变量名 `benchmark`/`requires`/`spec` 均合法。逻辑双蕴含 `<==>` 为词法运算符（优先级低于 `==>`）。

除 `self` 与 `Self` 外，保留关键字可作为 `fun` 声明名和 `.` 后的成员名（方法、关联函数、字段或模块成员访问），例如 `fun match(...)`、`value.match(...)`、`Type.match(...)`、`env.var(...)`。变量、参数、类型、模块路径、字段名和模式绑定等普通标识符位置仍不能使用保留关键字；裸写 `match(...)` 仍按关键字表达式解析，关键字函数名须通过成员访问调用。

以换行或右花括号结束语句，文件尾也可结束声明。圆括号、方括号和类型参数列表内允许换行。二元运算符、逗号、点或返回箭头之后允许续行。下一行以 `.` 加小写开头的名字（或 `.0`）开头时，接续上一行的后缀链；以 `.` 加大写名字开头的行是枚举短名，开始新的语句或分支。语句之间不写分号。结构体字段、枚举成员和匹配分支可用换行或逗号分隔，初始化项用逗号分隔。注解行只含注解，可并列多个，绑定到紧随的声明。

## 2. 声明和类型

```ebnf
file        = moduleDocLine* fileAnnotationLine* useDecl* item* ;
moduleDocLine = MODULE_DOC NEWLINE ;
fileAnnotationLine = fileAnnotation+ NEWLINE ;
fileAnnotation = "@!" ident ("(" list(expression) ")")? ;
docLine     = DOC_COMMENT NEWLINE ;
useDecl     = annotationLine* "use" path ("." "{" list(ident) "}")? ;
item        = docLine* annotationLine* visibility? (function | record | enumeration | interface
            | implementation | typeAlias | constant | staticItem | foreign | composition)
            | docLine* annotationLine* (example | benchmark) ;
annotationLine = annotation+ NEWLINE ;
visibility  = "pub" | "pkg" ;
annotation  = "@" ident ("(" list(expression) ")")? ;
composition = "annotation" ident "{" annotation+ "}" ;
signature   = "fun" memberName generics? "(" list(param)? ")" returnType? ;
returnType  = "->" "mut"? type ("from" list(sourcePath))? ;
sourcePath  = ("self" | ident) ("." ident)* ;
function    = ("const" | "async" | "spec" | "lemma")? signature fnContract block? ;
foreign     = "trust" "extern" string signature fnContract ;
fnContract  = (NEWLINE* ("requires" expression | "ensures" expression
            | "writes" ("()" | list(writeTarget)) | "decreases" list(expression)))* ;
writeTarget = place ("[" expression (".." | "..=") expression "]")? ;
param       = access? ("self" | ident ":" type) ;
access      = "mut" | "move" ;
generics    = "<" list(generic) ">" ;
generic     = ident (":" bounds)? ("=" type)? | "const" ident ":" type ;
bounds      = namedType ("+" namedType)* ;
type        = namedType | "dyn" namedType
            | "(" list(type)? ")" | functionType ;
functionType = "fun" "(" list(access? (ident ":")? type)? ")" returnType? ;
namedType   = path ("<" list(argument) ">")? ;
argument    = type | literal | "{" expression "}" ;
record      = ("copy"? "view"? | "mut" "view") "struct" ident generics?
              "{" (docLine* visibility? "spec" ident ":" type
                  | docLine* visibility? "invariant" expression | field)* "}" ;
field       = docLine* visibility? ident ":" type ;
enumeration = "copy"? "enum" ident generics?
              "{" (docLine* visibility? "invariant" expression | variant)* "}" ;
variant     = docLine* ident ("(" list(type) ")" | "{" field* "}")? ;
interface   = "interface" ident generics? (":" list(namedType))?
              "{" (docLine* annotation* (associatedType | ("spec" | "lemma")? signature fnContract block?))* "}" ;
associatedType = "type" ident (":" bounds)? ;
implementation = "trust"? "impl" generics? namedType ("for" namedType)?
                 "{" (docLine* annotation* visibility? (function | "spec"? constant | "spec" typeAlias)
                     | docLine* "type" ident "=" type | docLine* "destroy" block)* "}" ;
typeAlias   = "spec"? "type" ident generics? "=" type ;
constant    = "spec"? "const" ident (":" type)? "=" expression ;
staticItem  = "static" ident ":" type "=" expression ;
example     = "example" ident block ;
benchmark   = "benchmark" ident "(" param ","? ")" block ;
```

`self` 只能为首参，`destroy` 仅用于固有实现。接口方法可以给出默认函数体，外部声明不带函数体。编译器发行包中的内建声明还允许顶层函数及实现方法只给签名。`impl` 自身无可见性前缀。`//!` 模块文档注释只能出现在文件顶部，位于所有文件级注解、`use` 与顶层声明之前；`@!...` 文件级注解只能出现在 `//!` 之后、所有 `use` 与顶层声明之前（当前仅允许 `@!Os(...)`）；`///` 声明文档注释绑定紧随其后的顶层声明、结构体字段、枚举成员、接口成员或实现成员，且必须位于 `@Annotation` 之前，不得附着于 `use` 声明、悬空在文件尾/右花括号前或出现在代码块内部。`use` 声明之前仅允许 `@Os(...)` 注解行。多个泛型约束用 `+` 表示同时满足，效果约束（`NoAlloc`、`NoPanic`、`NoBlock`、`Pure`）可以出现在约束位置。类型实参位置的标识符按声明的类型或常量形参解析。路径来自文件或显式导入。`from` 后的字段路径必须从参数或 `self` 开始，且对调用方可见。返回位 `-> mut type` 必须带有 `from`，且只允许出现在顶层返回位。`mut view struct` 声明允许包含独占视图字段的结构体，不可与 `copy` 同时使用。

## 3. 控制流和表达式

```ebnf
block       = "{" statement* "}" ;
statement   = binding | constant | "return" expression? | "break" label? expression?
            | "continue" label? | (label ":")? loopStatement | "expect" expression
            | "spec" ("let" | "var") pattern (":" type)? ("=" expression)?
            | "spec" "assert" expression ("by" block)?
            | "spec" block | "trust" "assume" expression
            | expression (assignOp expression)? ;
loopStatement = "while" condition loopContract block
            | "for" access? pattern "in" expression loopContract block ;
loopContract = (NEWLINE* ("invariant" expression | "decreases" list(expression)))* ;
binding     = ("let" | "var") pattern (":" type)? ("=" expression)? ;
assignOp    = "=" | "+=" | "-=" | "*=" | "/=" | "%=" | "+%=" | "-%=" | "*%="
            | "&=" | "|=" | "^=" | "<<=" | ">>=" ;
condition   = expression ("is" pattern)? ;
pattern     = patternAtom ("|" patternAtom)* ;
patternAtom = "_" | literal ((".." | "..=") literal)? | "(" list(pattern) ")"
            | ("." ident | path) ("(" list(pattern) ")" | "{" list(fieldPattern) "}")? ;
fieldPattern = ident (":" pattern)? ;
expression  = prefix (binaryOp prefix)* ;
prefix      = ("!" | "-" | "~") prefix | "await" awaitTarget "?"* | operand ;
awaitTarget = postfix ;
operand     = access place | postfix ;
place       = (ident | "self") ("." (memberName | integer) | "[" expression "]")* ;
postfix     = atom (call | "." memberName | "." integer | "[" expression "]"
            | "?" | "as" type)* ;
call        = "(" list(expression)? ")" ;
atom        = literal | path turbofish? | hole | "(" list(expression)? ")"
            | "[" list(expression)? "]" | "." ident
            | namedType "{" initializer? "}" | closure | "trust" block
            | ifExpr | matchExpr | (label ":")? "loop" loopContract block
            | ("forall" | "exists") list(ident (":" type | "in" expression)) "=>" expression ;
turbofish   = "::" "<" list(argument) ">" ;
hole        = "hole" ("(" ident ")")? ;
ifExpr      = "if" condition block ("else" (block | ifExpr))? ;
matchExpr   = "match" access? expression "{" arm+ "}" ;
arm         = pattern ("if" expression)? "=>" (expression | block) ;
initializer = ".." access? expression ("," list(entry)?)? | list(entry) ;
entry       = ("." ident | ident) (":" expression)? ;
closure     = "|" list(closureParam)? "|" (captureList block | block | expression) ;
closureParam = access? ident (":" type)? ;
captureList = "[" list("move"? ident) "]" ;
```

- `let`、`var` 无初始化时只允许有显式类型的简单名字。`let`、`var` 和 `for` 的模式必须不可反驳。字段简写只在表达式与字段同名且无需消费具名资源时使用。`Table` 字面量的键写作 `.Member`，结构体字面量的字段写作 `name`。
- `if`、`while`、`for`、`match` 头部的第一个未嵌套块开始控制体。条件中直接出现聚合构造时加括号。`else` 绑定最近的未结束条件。作为值的分支要求完整且类型相容，块的值是最后一个不带后续语句的表达式。`break value` 只用于 `loop`，使 `loop` 产生该值。
- `mut` 和 `move` 前缀只接受位置表达式，之后不能直接跟调用。需要对消费后的值调用方法或求 `?` 时加括号，如 `(move handle).join()`、`(move response)?`。方法接收者的访问方式由签名决定，调用处不标记 `self` 和 `mut self`。
- 闭包参数之后的 `[` 仅当其匹配的 `]` 后紧跟 `{` 时才开始捕获列表，此时闭包体必须是块。`||` 在闭包起始位置表示空参数列表。
- 尖括号只在类型位置打开类型实参列表。表达式中的显式类型实参必须写 turbofish `::<...>`，如 `sizeOf::<T>()`、`Vec::<U8>.withCapacity(16)`。嵌套泛型的连续右尖括号逐层关闭。
- 优先级从高到低依次为后缀、前缀（`!`、`-`、`~`、`await`）、乘除余（`* / % *%`）、加减（`+ - +% -%`）、移位、按位与、异或、按位或、范围、关系、相等、逻辑与、逻辑或。`await` 为前缀运算，优先级低于后缀链（`.`、`()`、`[]`）且与一元前缀同级右结合；紧跟在 `await` 操作数最末尾的连续 `?` 绑定在 `await` 外层（因此 `await fetch(url)?` 等价于 `(await fetch(url))?`，`await conn?.read(move buf)?` 中前一个 `?` 作用于 `conn`，末尾 `?` 作用于 `await` 结果），在 `await` 结果上继续链式调用同步方法需加括号如 `(await fetch(url)?).len()`。比较和范围不可链式结合，其他二元运算左结合。逻辑运算短路。赋值只能作为语句。
- 契约表达式另有蕴含 `==>` 与双蕴含 `<==>`，优先级最低且右结合；`old(expr)` 只出现在 `ensures` 中。两者都不能出现在普通代码里。
- 源码位置使用 UTF-8 字节，错误恢复不能吞掉后续完整声明或为缺失表达式伪造已验证值。
