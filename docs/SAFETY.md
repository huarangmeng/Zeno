# 所有权、视图与安全边界

## 1. 位置和状态

每个资源只有一个拥有者。编译器对局部位置、字段及已证明不重叠的元素范围分别跟踪未初始化、部分初始化、已初始化、已移动和可能初始化。读取、借用或移动要求所有到达路径上均已初始化。`let` 每条路径至多成功初始化一次，且其整个值深不可变。`var` 在移动后可重新赋值。合流点的可能初始化位置必须按路径有条件地销毁。

- 默认参数和 `self` 是只读访问，不能消费、返回为拥有者或放入拥有容器。Copy 值可以复制。
- `mut` 在最后一次使用之前要求唯一可写，排斥重叠的读写。不同字段可证明分离，任意两个运行期索引不能假设分离，交换元素使用 `swap(i, j)` 等 API。`mut` 允许替换并恢复完整有效的值，不能留下空洞。
- `move` 要求拥有该位置且无冲突访问。具名非 Copy 值进入任何拥有位置都要显式标记。临时值直接交付。泛型未证明 Copy 时，按可能非 Copy 检查。
- `move self` 及 `move` 参数取得拥有权，可在函数内修改。消费接收者的方法调用写作 `(move handle).join()`。
- 深拷贝必须显式 `clone()`。`Shared.clone()` 增加引用计数。不能隐式克隆、装箱或增加引用计数。

```zeno
pub fun transfer(move data: Buffer) -> Buffer {
    let local = move data
    return move local
}
```

赋值先求右值。成功时销毁旧值，再写新值，不能重复求值目标。失败路径清理已求值的临时值，未被移动的原目标仍有效。聚合按源码顺序初始化，部分初始化失败时只逆序销毁已初始化字段。完整对象先运行自己的 `destroy`，再按字段声明逆序销毁，物理布局不改变此顺序。

`destroy` 只能由编译器调用，隐式要求 `@NoPanic` 和 `@NoAlloc`，禁用失败传播和挂起。可失败的关闭操作放在显式方法里。在类型自己的固有实现内部，`let File { handle, .. } = move self` 拆开自身：被取出的字段交给新拥有者，未取出的字段按各自规则销毁，自身的 `destroy` 不再运行。实现外部不能拆开带自定义销毁的类型，也不能移出它的非 Copy 字段。`destroy` 体中 `self` 可写，可以移出字段交给其他函数消费，被移出的字段不再按字段规则销毁。其他对象移出字段后，剩余字段可单独访问，整体不可用，直至可写位置重新补齐。正常退出及提前返回逆序清理所有仍拥有的值。

## 2. 可逸出类型、视图与借用返回

每个类型要么**可逸出**，要么是**视图**。视图的值引用别处的存储，不能比那份存储活得更久。视图按别名能力与析构语义分为三类：

| 视图类别 | 代表类型 | 说明 |
| --- | --- | --- |
| 共享视图 | `Text`、`Slice<T>`、`ArenaRef`、普通 `view struct` | 只读视图，无自定义销毁，不持有独占写权限；`Text`、`Slice<T>`、`ArenaRef` 及标注 `copy` 的 `view struct` 可复制，复制保留来源。`view struct` 禁止直接或间接包含独占视图字段 |
| 独占视图 | `MutSlice<T>`、`mut view struct` | 持有唯一可写权限的视图，永不可复制，可临时重借出，或经 `move` 消费拆分 |
| 守卫视图 | `MutexGuard<T>`、`TaskGroup<T>`、带自定义 `destroy` 的视图 | 拥有词法清理义务的视图，永不可复制，按词法作用域末尾（或显式 `move` 消费）运行 `destroy` |
| 借用捕获的闭包 | 借用外部变量的闭包 | 来源是被借用捕获的变量，按捕获访问方式计入只读或独占 |
| 泛型实例 | `Option<Text>`、`(Text, USize)`、`Vec<Text>` | 任一类型实参是视图时整个实例是视图；含独占视图实参时成为独占视图 |

其余类型（含 `Box<dyn I>`、`Shared<dyn I>`）可逸出，并自动满足预导入的标记约束 `Escapable`。把值交给独立线程、运行时或 `static` 的泛型 API 用 `Escapable` 约束类型参数。**视图只能放进视图**：视图可以作为局部值、参数、返回值、视图结构体字段和视图泛型的元素，不能进入可逸出类型的字段、`static`、独立线程、独立任务或逃逸到这些位置的闭包。包装在类型别名、元组或泛型中不能绕过限制。普通 `struct` 含视图字段是错误，应改为 `view struct`；`view struct` 含独占视图字段是错误，应改为 `mut view struct`。

`let` 绑定保持深不可变：对 `let` 绑定的 `MutSlice<T>`、`mut view struct`、`Box<T>` 或 `MutexGuard<T>` 不能执行写入或调用 `mut self` 方法；写入要求 `var` 绑定、`mut` 参数或 `move` 参数。`Shared<T>.value` 始终只读，即便绑定在 `var` 变量上也只能重绑句柄，不能修改共享内容。

每个视图值有**一个**来源集合，视图结构体和视图泛型的来源是其所有视图成分来源的并集。独立的只读静态数据（如字符串字面量）是始终有效的静态来源。

解构视图聚合时，模式绑定的视图继承原值的来源。比如匹配 `Option<Bytes>` 得到的字节切片仍借用原缓冲区，不能逃出其生命周期或与对该缓冲区的写入重叠。

### 单值借用返回模式

Zeno 不引入一等单值借用类型。函数与方法在顶层返回位可通过显式 `from` 直接返回借用位置，与参数借用对称：

- 非视图或泛型返回类型不写 `from`（`-> T`）表示返回拥有值；
- 显式写 `-> T from ...` 表示返回只读借用位置，函数体返回指向声明来源的有效位置；
- 显式写 `-> mut T from ...` 表示返回独占可写借用位置，函数体以 `return mut place` 返回指向声明中 `mut` 来源的可写位置；
- 借用返回模式仅允许出现在函数顶层返回位，不能作为 `Option`、`Vec` 或结构体字段的类型实参。

在调用处绑定借用返回结果：

- `let x = call()` 接收 `-> T from ...`：若 `T` 为非 `Copy`，`x` 是只读借用位置（与 `x: T` 参数规则一致：不可 `move`、不运行 `destroy`、按 NLL 保护来源至最后一次使用）；若 `T: Copy`，立即按值复制并解除对来源的借用；
- `var x = call()` 接收 `-> mut T from ...`：无论 `T` 是否 `Copy`，`x` 均为独占可写借用位置（与 `mut x: T` 参数规则一致：`x = newVal` 原地销毁并覆写目标槽位，不能改绑到另一槽位，不可 `move`，按 NLL 保护来源至最后一次使用）；
- 用 `let` 接收 `-> mut T from ...` 或用 `var` 接收非 `Copy` 的 `-> T from ...` 是错误；
- 链式访问（如 `users.at(slot).name.view()`、`users.atMut(slot).visits += 1`）将临时借用位置活到语句结束或按来源传递给派生视图。

## 3. 返回来源 `from`

返回类型含视图的函数，或以单值借用模式返回位置的函数，用 `from` 声明结果可以引用的来源。`from` 只约束结果引用哪些存储，不延长存储有效期，不复制，也不会把只读访问提升为所有权。

```zeno
pub fun removePrefix(text: Text, prefix: Text) -> Text from text {
    if text.startsWith(prefix) {
        return text.dropFirst(prefix.len())
    }
    return text
}

pub fun longer(a: Text, b: Text) -> Text {
    if a.len() >= b.len() {
        return a
    }
    return b
}
```

### 默认来源

未写 `from` 时，来源只由签名决定，不读取函数体：

1. 返回类型不含视图时没有来源（即返回拥有值；需要单值借用返回时必须显式写出 `from`）。
2. 方法的接收者不是 `move self` 时，来源是 `self`；若接收者是 `move self` 且为非守卫视图（如 `Option<Text>.okOr`），默认来源仍包含 `self` 及其他非标量参数。
3. 其余情况下，来源是所有非标量参数的并集（`move` 拥有者参数除外）。`longer` 的默认来源因此是 `a, b`。

默认来源是上界。函数体返回了默认集合之外的来源时在定义处报错。`from` 只用于收窄视图来源或显式声明单值借用返回。公开函数的来源因此完全由签名给出，修改函数体不会改变公开契约。

### 继承、借用、重借用与来源屏障

来源参数的类别决定来源的含义，无需额外生命周期标注：

| 来源参数 | 含义 | 调用方受到的约束 |
| --- | --- | --- |
| 共享视图（`Text`、`Slice<T>`、`Lexer` 等，含 `mut self`） | **继承**：结果的来源等于实参自身的底层来源 | 实参变量不被锁住，只要求其底层存储存活 |
| 独占视图（`MutSlice<T>`、`mut view struct`）经只读或 `mut` 传入 | **重借用**：锁住该视图实参并保持其底层来源活跃 | 结果最后一次使用之前，实参不可写（只读重借用）或不可任何访问（独占重借用） |
| 守卫视图（`MutexGuard<T>`、带自定义 `destroy` 的视图） | **来源屏障**：结果只能借用该守卫本身，绝不穿透继承其底层来源 | 锁住守卫本身；结果生命周期不能超过守卫的词法作用域或显式消费 |
| 只读借用的非视图参数（`packet: Packet`） | **共享借用**：结果指向该实参 | 结果最后一次使用之前，实参不能被写、移动或销毁 |
| `mut` 借用的非视图参数 | **独占借用** | 结果最后一次使用之前，实参不能以任何方式访问 |
| `move` 非守卫视图参数（如 `MutSlice.splitAt`、`Option<Text>.okOr`） | **来源转移**：实参已消费，结果继承其原先的底层来源 | 实参已失效，原底层存储保持受保护至结果最后一次使用 |
| `move` 非视图拥有者参数或 `move` 守卫视图 | **禁止作为来源** | 不适用 |

`from packet.bytes` 只借用该字段，结果存活期间 `packet` 的其他字段仍可访问和修改。字段路径必须对调用方可见。共享视图类型的方法返回 `from self` 时是继承，结果不锁住接收者，因此下面的词法分析器可以在持有词元的同时继续推进：

```zeno
pub view struct Lexer {
    input: Text
    pos: USize
}

impl Lexer {
    pub fun new(input: Text) -> Lexer {
        return Lexer { input, pos: 0 }
    }

    pub fun next(mut self) -> Option<Text> {
        if self.pos >= self.input.len() {
            return None
        }
        let start = self.pos
        self.pos = self.input.len()
        return Some(self.input.slice(start, self.pos))
    }
}
```

### 验证步骤

1. 把 `from` 中的名称解析为形参、`self` 或它们的可见字段。拒绝不存在、重复、`move` 拥有者、`move` 守卫视图或基础标量参数。`-> mut T` 必须写出 `from`，且至少包含一个 `mut` 来源或可写视图来源。
2. 对共享视图参数、拥有者的 `view()`、字段、纯借用返回和子切片传递底层来源；对独占视图参数和守卫视图建立重借用/屏障边；对 `move` 非守卫视图转移原底层来源。复制共享视图保留来源。调用其他函数时用实参来源替换其摘要中的形参位置。条件合流取并集。
3. 每条返回路径都必须证明来源是声明集合的子集。`if` 和 `match` 表达式的结果保留所有会产生值的分支的来源；块表达式的尾值不能借用在该块结束时销毁的存储。`None` 等无视图路径无需提供来源。静态只读数据可安全返回。指向局部拥有者、临时堆缓冲区、局部守卫或已销毁资源的视图与借用一律拒绝。

   赋值不能将借用保存到比其来源活得更久的作用域；分支内的赋值合并其可能来源。同一次调用中，已求值的视图实参至少活到调用结束。判断能否移动拥有者时，也要考虑下一轮循环对外层绑定的读取。
4. 调用者按摘要保护所有来源，直到结果最后一次使用（守卫视图则至词法销毁或显式消费）。扩大来源集合，或把 `view struct` 改为 `mut view struct`，都会收紧调用方约束，必须进入接口差异和增量失效判断。
5. 以 `mut` 方式调用接收者为视图的方法时（如 `Lexer`、`Vec<Text>`、`TaskGroup<T>`），保守地认为其他视图实参可能被存入接收者，调用后接收者的来源并入这些实参的来源。接收者可逸出时此规则不适用。
6. 函数类型的返回值不能引用其参数，除非函数类型写出 `from`。实现接口方法时返回来源不得超出接口约定。

## 4. 容器和分配器

```zeno
fun invalidation(mut data: Vec<U8>) -> USize {
    let bytes = data.view()
    data.push(0)  // 错误，下面仍使用 bytes
    return bytes.len()
}
```

活跃视图与借用禁止销毁、移动或重分配底层存储，禁止重叠的元素修改。若最后一次读取位于 `push` 前，可解除访问。`Vec`、`Slice`、`MutSlice` 对 `T: Copy` 提供 `get(i) -> Option<T>`，对任意 `T` 提供 `@Requires(i < self.len())` 的 `at(i) -> T from self`、`atMut(i) -> mut T from self` 及下标 `a[i]`；`view()` 返回 `Slice<T>`，`viewMut()` 返回 `MutSlice<T>`，`MutSlice.splitAt(move self, mid)` 消费并拆分为两段互不重叠的可写切片。`Map<K, V>` 对 `V: Copy` 提供 `get(key) -> Option<V>`，对任意 `V` 提供 `find(key) -> Option<MapSlot>` 与 `@Requires(self.hasSlot(slot))` 的 `at(slot) -> V from self`、`atMut(slot) -> mut V from self`。`MapSlot` 为不透明 `Copy` 句柄（含槽位 dense 索引与 map 结构代际）：修改槽位内值不改变容器结构，不使 `hasSlot` 事实失效；`insert`/`remove`/`clear`/`shrinkToFit` 使结构事实失效，且运行时检查防止陈旧槽位误访复用桶。索引不移出非 Copy 元素，使用 `pop`、`removeAt`、`replaceAt` 等 API 维持完整初始化。越界与槽位检查只有在证明成立时可消除。

拥有容器的分配器是类型参数：`Vec<T, A: Allocator = GlobalAllocator>`。容器按值保存分配器句柄。`GlobalAllocator` 和 `PageAllocator` 可逸出。`ArenaAllocator` 拥有一块区域，`arena.handle()` 返回视图 `ArenaRef`，于是 `Vec<T, ArenaRef>` 按第 2 节成为视图，不能逃出该区域。区域约束因此与来源规则一致，不另设逃逸规则。将拥有者装箱或移动不能扩大其来源。

## 5. 内部可变性

只读访问默认意味着值不变。唯一的例外是编译器认识的原语 `Interior<T>`：经只读访问修改其内容需要 `trust` 与 `rawMemory` 授权，并由包装类型证明同步正确。

- 含 `Interior<T>` 的类型不提供只读不变证据，后端不能为其只读访问添加 `readonly` 或 `noalias`。
- 含 `Interior<T>` 的类型不会自动获得 `Sync`，需经 `trust impl` 和清单的 `threadSafety` 授权。
- `Interior.new` 接管内部值。单元离开作用域时销毁内部值；`intoInner` 消费单元并将该值交给调用方。内部值不可直接构造、投影或解构。
- 经只读接收者修改内部状态计入 `State` 效果，同步操作另计 `Sync` 效果。`@Pure` 拒绝两者。
- `Atomic<T>`、`Mutex<T>` 与带内部状态的分配器都建立在 `Interior<T>` 之上。

## 6. 低层操作与并发

`trust` 仅允许经清单授权的底层操作。类型、初始化、销毁、来源、访问和线程安全规则仍然生效。裸地址不带有效期、唯一性或对齐证明。包装 API 必须验证非空、长度、对齐、别名和所有权约定。不得因 `trust` 添加后端优化属性。

跨线程移动要求可逸出且满足 `Send`，只读共享要求 `Sync`，共享写入须有互斥或原子同步。视图只允许进入证明已在有效期内收尾的作用域任务。`async` 函数体不能在 `await` 两侧持有指向自身局部变量的视图或借用，也不能跨 `await` 持有 `MutexGuard<T>` 等不可挂起守卫（E0507）。详见 [并发](CONCURRENCY.md) 和 [FFI](FFI.md)。

诊断至少标明失败操作、原移动或借用位置及阻止结束访问的最后使用点。来源错误还要标出声明或默认来源、实际来源和使存储失效的退出边，并在默认来源过宽时建议补写 `from`。
