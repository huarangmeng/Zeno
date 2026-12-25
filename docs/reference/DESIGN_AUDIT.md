# Zeno v0.3 设计冻结

本文件是当前设计决策入口，冻结适用于源码、库声明、生成绑定、诊断和测试。

## 一份函数声明要回答的问题

| 问题 | 冻结决定 | 验证位置 |
| --- | --- | --- |
| 名字来自哪里 | 文件名即模块名，默认文件私有，`pkg` 和 `pub` 分级，跨文件显式 `use`。普通函数不重载 | [模块规则](MODULES.md) |
| 谁能写、谁接管资源 | 默认只读，写入用 `mut`，消费具名非 Copy 拥有者用 `move`。接收者访问由方法签名决定，消费接收者写 `(move x).f()`。`let` 深不可变，内部可变性只能经 `Interior<T>` | [安全规则](SAFETY.md) |
| 返回视图依赖谁 | 类型分为可逸出与视图，视图只能放进视图。来源写在签名里 `-> Text from text`，未写时只按签名取默认来源。视图参数继承来源，拥有者参数被借用 | [来源证明](SAFETY.md) |
| 可以失败吗 | `Result`、`Option`、后缀 `?`（可经 `ErrorFrom` 转换）和穷尽 `match`，失败走正常清理边。整数溢出默认检查 | [语言规范](SPEC.md) |
| 有什么副作用 | 函数效果默认推导，泛型效果在实例化处透明结算。接口方法采用封闭世界，用 `@May` 放宽。函数注解只表示禁止。公开效果写入提交的 `Zeno.api` | [契约](CONTRACTS.md) |
| 编译器能证明什么 | 规范化的可判定事实系统决定程序是否被接受。库用 `@Requires` / `@Ensures` 写出事实 | [事实系统](CONTRACTS.md) |
| 是否产生专门代码 | 命名泛型静态派发，`dyn` 明示接口表，借用与堆所有权分离，分配器是容器的类型参数。`const fun` 限定编译期调用 | [性能](PERFORMANCE.md) · [求值](COMPTIME.md) |
| 如何异步 | `Future<T>` 轮询模型，前缀 `await`，不引入地址固定，丢弃即取消 | [并发](CONCURRENCY.md) |
| 如何让 AI 接手 | 类型化占位符 `hole(name)` 携带局部事实，`example` 以 `expect` 表达可执行期望，结构化诊断和 API 差异报告可复核 | [工具协议](CONTRACTS.md) |
| 一处修改影响哪里 | 接口摘要和函数体分开失效，按实际读取建立依赖，检查不生成机器码，共享缓存有硬预算 | [编译模型](COMPILATION.md) |

## 语法和 API 的唯一入口

- [语法](GRAMMAR.md) 定义 `fun`、`let`、`var`、`copy`、`view struct`、`mut view struct`、借用返回模式 `-> [mut] T from`、函数类型、前缀 `await`、`use`、`dyn`、换行、注解、闭包捕获列表和表达式。源码标识符区分大小写。包、目录、源码文件、模块、函数和其他值使用小驼峰，类型、枚举成员与注解使用大驼峰。除 `self` 与 `Self` 外，保留关键字可作为 `fun` 声明名与 `.` 后的成员名；普通标识符位置仍不能使用保留关键字。
- [核心库](STDLIB.md) 定义 `Text` / `String`、`Bytes` / `MutBytes` / `Buffer`、`Slice<T>` / `MutSlice<T>` / `Vec<T, A>`、`Box<T>` / `Shared<T>` / `MutexGuard<T>`、`Map<K, V>`（`MapSlot` + `at`/`atMut`）、`Array<T, N>` 和穷尽 `Table<K, V>`。主题系统是普通用户代码，见 [theme.zn](../../examples/theme.zn)。
- [运行时安全](SAFETY.md)、[并发](CONCURRENCY.md) 与 [ABI](FFI.md) 共同约束后端。任何注解、优化等级和缓存命中都不能放宽这些条件。
- [测试计划](TESTING.md) 区分可运行测试和待前端接入的规格。时间和空间指标是验收目标，不能当成实测结果。

## v0.3 相对 v0.2 的变化

| 领域 | 变化 |
| --- | --- |
| 借用 | 不引入单值借用类型，改以顶层借用返回模式 `-> [mut] T from`、`MutSlice<T>`、`view struct`/`mut view struct`、守卫视图 `MutexGuard<T>` 和视图泛型统一借用；`Box`/`Shared`/`MutexGuard` 支持自动投影到 `.value`；`Vec`/`Slice`/`Map` 提供 `at`/`atMut` 与 `MapSlot`（`Copy` 仍提供 `get`）；分配器区域并入视图规则 |
| 来源 | `@From` 注解改为签名中的 `from`，可写字段路径；默认来源只看签名 |
| 效果 | 删除函数上的 `@IO`；新增 `@May`、`@Total`、效果约束和透明泛型效果；接口方法采用封闭世界；新增 `Zeno.api` |
| 内部可变性 | 新增 `Interior<T>` 与 `State` 效果 |
| 函数类型 | 新增 `fun(mut T) -> R`，`Fn`/`MutFn`/`OnceFn` 以函数类型为参数，闭包参数可带访问方式，闭包有显式捕获列表 |
| 语法 | 接收者不标 `mut`，消费接收者写 `(move x).f()`；前缀 `await`；turbofish；`const fun`；注解可同行；`loop`、标签、守卫、`for` 解构、元组 `.0`、补全复合赋值、前导点续行；枚举短名 `.Member`；`hole(name)`；`example` 中的语句与 `expect` |
| 语义 | 整数默认检查，`+%` 等显式回绕；块的值；规范化事实系统与更强的契约语言；类型可在自身实现内拆开自己 |
| 库 | 运算符接口与 `@Derive`；字符串插值与 `Format`；`ErrorFrom`；`Iterator` 与关联类型；`Future`、`Poll`；`len()` 改为方法，`drop` 改名 `dropFirst` |
| 文件 | 源码文件名改为小驼峰，与模块名一致 |

## 修改冻结项的条件

改变一条规则时，同步更新语法或语义、使用它的示例、正反用例及增量失效条件。涉及默认分配、动态派发、共享状态或运行时初始化时，还要给出原生代码验收方法。会改变公开调用约束的修改必须出现在 API 差异报告中。
