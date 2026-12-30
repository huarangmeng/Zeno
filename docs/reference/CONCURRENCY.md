# 并发与异步

本文说明 Zeno 从语言、标准库到纯 Zeno 运行时的完整并发与异步设计：值如何跨线程，`async`/`await` 如何降低为协程状态机，任务如何分配、调度、取消和唤醒，异步 IO 如何把阻塞操作移出 async worker，以及关键布局与性能取舍。

## 1. 跨线程的值与同步边界

`Send` 允许所有权跨线程转移，`Sync` 允许并发只读访问。只有可逸出类型能交给独立线程或独立任务，视图只能交给证明在其来源有效期内收尾的作用域任务。容器按其内容和分配器决定能力；未来的 `ThreadLocalAllocator` 不允许分配的容器跨线程转移，当前它不实现 `Allocator`。`Shared<T>` 跨线程使用要求 `T` 同时满足两者。裸地址、线程局部资源和含 `Interior<T>` 的类型不能自动得到跨线程能力，人工承诺须经 `trust impl` 和清单的 `threadSafety` 审计。

```zeno
use std.thread.{Thread, ThreadError}

pub fun count(move data: Buffer) -> Result<USize, ThreadError> {
    let worker = Thread.spawn(|| [move data] { data.len() })?
    return (move worker).join()
}
```

独立线程消费工作闭包，闭包和返回值都必须满足 `Escapable + Send`。启动失败时被接收的工作项仍要销毁一次。线程句柄独占一次收尾权，`join` 等待完成并交付结果。正常收尾使工作线程的写入对等待方可见。系统等待失败后仍持有的原生句柄由包装层处理。不可静默遗失线程或二次释放。

## 2. 共享写入

- `Mutex<T>.lock()`（与非阻塞 `tryLock()`）返回内建守卫视图 `MutexGuard<T>`（来源为 `self`），正常离开作用域、提前 `return`、失败传播 `?`、`break`/`continue` 均按词法清理顺序自动解锁，也可通过 `MutexGuard.unlock(move guard)` 显式提前解锁。
- `MutexGuard<T>` 自动投影内部 `T` 的字段和借用接收者的方法（`let` 绑定只读，`var` 绑定唯一可写），整体赋值或显式区分使用 `.value`。投影不转移载荷的所有权。`MutexGuard<T>` 是来源屏障：经 `guard` 派生的视图或借用只能锁住局部 `guard`，不能穿透继承 `Mutex`，因此无法逃出解锁边界。`MutexGuard<T>` 禁止跨越 `await` 挂起点（E0507），结构性保证禁止持锁挂起。
- 使用 `Mutex.new`、`Mutex.tryNew` 和 `Atomic.new` 初始化同步对象；`MutexGuard` 只能由成功的加锁操作获得。这三种类型不能用结构体字面量构造。
- `Mutex.new` 在宿主互斥量创建失败时终止程序；在受保护值的存储分配失败时，先释放已创建的宿主互斥量，再按根包配置的 OOM 策略处理。`Mutex.tryNew(move value)` 在任一阶段失败时返回 `Err(value)`，由调用方重新取得原值的所有权；成功时返回 `Ok(mutex)`。
- `Atomic<U64>`、`AtomicBool`、`AtomicU32`、`AtomicUsize` 的 `load`、`store`、`exchange` 和 `compareExchange` 都采用顺序一致性；整数类型另支持 `fetchAdd`/`fetchSub`，`AtomicBool` 支持 `fetchXor`。读改写操作返回观察到的旧值；`compareExchange` 还返回比较是否成功。`AtomicBool` 使用单字节内联存储，`AtomicU32`/`AtomicUsize` 分别使用 4/8 字节，均可通过 `Shared` 跨线程共享。接口通过只读接收者操作内部状态，见 [内部可变性](SAFETY.md)。
- `Once.call` 可能等待其他调用者完成初始化。`CFunction` 的签名不记录回调效果，因此调用保守地计入初始化器可能产生的 `Alloc`、`Panic` 和 `IO` 效果。
- `Condvar.waitTimeout` 接收纳秒超时 `U64`，向宿主条件变量向上取整到毫秒；`std.sync` 不依赖 `std.time`，保持同步原语位于 `std.io`/`std.task` 之上的分层无环。
- 同步操作计入 `Sync` 效果，经只读接收者修改内部状态计入 `State`。`@Pure` 禁止两者。可能等待的锁、`join`、`Executor.run` 和隐式同步收尾计入 `Block`，无法满足 `@NoBlock`。

### 2.1 并发 Map

`std.concurrentMap.ConcurrentMap<K,V>` 对单键操作提供线性化语义。使用 `Shared.new(ConcurrentMap::<K,V>.empty())` 取得共享所有权，工作线程在启动时克隆句柄，无需为每次查询克隆。跨线程能力沿用值、锁和分配器的既有规则。只需偶尔共享，或必须原子地同时修改多个键时，使用 `Mutex<Map<K,V>>`。

- `empty()` 默认 64 片；`withCapacity(total, shardCount)` 要求正的二次幂，否则 panic。总预留按片平分，余数分给前面的片，并非任意键分布下都不会扩容。每片一个宿主锁和一张独立增长的表；片越多，锁和小表的常驻开销越大。
- `insert` 返回被替换的拥有值，`tryInsert` 在存储分配失败时返回原键和值；`remove` 交还拥有值。`get` 只复制 `Copy` 值。查找、删除和更新支持 `KeyView`（如用 `Text` 查 `String`）。
- `update(key, f)` 对存在的 `Copy` 值在同一临界区读、变换、写回，返回 true；缺键返回 false 且不调用 f。`withValue(key, f)` 可读取非 Copy 值，但返回结果必须是 `Escapable`。回调是同步调用，应短小；不要在回调中重入本表或等待需要这把锁的工作。锁内调用用户定义的键比较时也遵守相同规则。
- 查询键在加锁前计算混合哈希，使用从位 32 起的位选择分片；片内复用同一哈希的低位与高七位探测。底层 `alloc.map.MapHash.of(query)` 可复用在等价查询上，错误的查询哈希可能未命中；仍检查键相等。插入用 `PreparedMapKey.new(move key)` 将键与哈希绑定。键留在表内期间必须保持哈希与相等关系稳定。
- 不提供跨片事务、全局长度、迭代器或能离开锁的槽位。不同片的操作可以并行，同一热键仍串行。分片锁可能阻塞线程，没有无锁或公平性保证。

吞吐调优可用 `zeno build lib/zeno/std/benchmark/concurrentMap.zn --release -o out/map-bench` 后运行该程序。用 `ZENO_BENCH_STRIPED_FIRST=1` 交换测量顺序。输出单锁及分片版本的总耗时与每 256 次操作采样一次的 P99（纳秒）；每行在计时后核对结果。分片数应结合实际线程数、键分布和内存预算选择。

若所有写入只需在工作线程汇合后可见，另用同目录的 `mapBulk.zn` 比较。分别传 `single`、`striped` 和 `local`，加 `reserve` 测预留容量；该程序计入构造、线程启动与本地表的最终归并，可逐进程比较峰值内存。

对长期共享且同时访问许多不同键的表，可在自己的机器上比较 64 与 128 片：向 `map-bench` 传 `64` 或 `128`，分别测单线程、4/8 线程分散访问和 8 线程单热键；再加 `empty` 测创建 256 张空表的时间和进程峰值内存。加片数不会使同一个键上的操作并行。

## 3. Future 与 async

```zeno
pub interface Future<T> {
    fun poll(mut self, mut cx: Context) -> Poll<T>
}

pub enum Poll<T> {
    Ready(T)
    Pending
}
```

`Future` 和 `Poll` 由 `core.future` 提供。`poll` 返回 `Pending` 前必须通过 `cx.waker()` 登记唤醒器（`Context.waker(self) -> Waker from self` 零拷贝借用，需要保存时显式 `.clone()`），完成后不得再被推进。约束写作 `F: Future<T>`。

异步函数降低为可挂起/恢复的状态机：`await` 返回 `Pending` 时保存当前状态并让出，外部调用 `Waker.wake` 后执行器重新轮询并从原挂起点恢复。`Context` 和 `Waker` 由执行器提供，调用方不能用结构体字面量构造。

- 所有 `async fun f(...) -> T` 的调用都返回一个实现 `Future<T>` 的协程状态机 future，函数体在首次 `poll` 时才执行；构造 future 本身不产生副作用，也不要求在任务上下文中调用。是否包含 `await` 不再改变求值时机，因此 `spawn(f())`、`Executor.run(f())` 与直接 `await f()` 语义一致。
- 返回来源按普通函数规则：借用了参数的 future 是视图，默认来源是全部借用参数，可以用 `from` 收窄。`async fun` 的效果由函数体推导，在 `poll` 时发生。
- `await` 是前缀运算，只能出现在 async 函数体内：`let (result, buf) = await stream.read(move buf)`。紧跟在 `await` 操作数末尾的 `?` 绑定在 `await` 外层，`await fetch(url)?` 等价于 `(await fetch(url))?`，先等待再传播失败。
- 挂起点保存存活值、初始化状态和下一状态，不隐式启动线程或按值装箱。状态机可以自由移动，因此**不引入地址固定**：async 函数体不能在 `await` 两侧持有指向自身局部变量的视图或借用，也不能跨 `await` 持有 `MutexGuard<T>`（E0507）。需要跨挂起点使用的缓冲区通过所有权传递，IO API 采用完成式签名，如 `read(mut self, move buffer: Buffer) -> (Result<USize, IoError>, Buffer)`，操作结束后把缓冲区交还调用者。
- 丢弃一个未完成的 future 即在其当前挂起点取消：状态机按普通作用域规则清理已初始化的值，不再继续执行。`destroy` 不能挂起，需要异步收尾的资源提供显式的 `async fun close(move self)`。
- 跨线程推进的 future 要求自身可逸出，并且所有跨挂起点的存活值满足 `Send`。不能证明安全的唯一访问不得跨挂起点。

## 4. 编译器：async lowering

### 4.1 协程状态机

编译器对所有 async 函数统一使用 LLVM 协程内部函数（`llvm.coro.*`）生成状态机，函数定义带 `presplitcoroutine`：

1. `emitAsyncPrologue` 在函数入口获取 `llvm.coro.size()`，把协程帧与固定 32 字节控制头合并为**一次** `runtime.alloc.allocate` 分配。分配基址即控制头地址 `ctrl`，协程帧从 `ctrl + reserve` 开始（`reserve` 为控制块大小按 16 字节/结果对齐向上取整）。
2. 控制头布局（恰好 32 字节，后接结果 payload）：

   | 偏移 | 字段 | 含义 |
   | --- | --- | --- |
   | `0` | `frame` | 协程帧指针；完成后置空表示帧已销毁 |
   | `8` | `cx` | 最近一次 `poll` 传入的 `Context` 拷贝（跨挂起点只读访问） |
   | `16` | `done` | `0` 未完成，`1` 已完成并可读取 payload |
   | `24` | `total` | 本次单次分配的总字节数（header + reserve + frame），析构时按此释放 |

   结果 payload 从 `max(32, alignUp(32, align(result)))` 开始；控制头整体对齐为 `max(16, align(result))`。构造器 `.ctor` 调用协程入口并返回 `ctrl` 指针，`AsyncFuture` 只保存该指针。
3. 每个 `await` 降低为 `MirTerminatorKind.AwaitCheck`：调用 future 的 `poll`，若 `Ready` 直接进入结果块，若 `Pending` 把状态写入帧并 `llvm.coro.suspend` 让出；`Waker.wake` 通过任务节点重新入队后，下一次 `poll` 从挂起点恢复。
4. 完成路径把结果写入 `ctrl + payloadOffset`、把 `done` 置 `1`，随后挂起到 `async.final` 结束。`emitAsyncFuturePollShim` 先检查 `done`：已完成时直接读取 payload 返回 `Ready`；未完成时把 `Context` 拷贝到 `ctrl+8`，`llvm.coro.resume(frame)`，若本次执行完成则 `llvm.coro.destroy(frame)` 并把 `frame` 置空，再返回 payload。
5. future 析构时读取 `ctrl`：若 `frame != null` 调用 `llvm.coro.destroy`，然后按 `ctrl+24` 的总字节数与结果类型对齐释放整块内存。这样取消/丢弃未完成 future 只触发一次帧清理和一次释放。

单一路径保证“future 构造不执行函数体”的语义对所有 async 函数一致；无挂起函数可由 LLVM 对无 suspend 的状态机做内联优化，不再维护第二套 immediate 构造器或提前求值路径。

## 5. 标准库：单一任务模型与异步 IO

### 5.1 公共 API

| 入口 | 类型 | 作用 |
| --- | --- | --- |
| `Executor.withWorkerCount(count)` / `withWorkerCounts(asyncWorkers, blockingWorkers)` / `withConfig(asyncWorkers, blockingWorkers, ioReactors)` | 创建执行器 | 配置固定 async/blocking worker 池与懒启动 I/O Reactor 分片数，至少一个 worker 池非零 |
| `Executor.run(move future)` | 同步根入口 | 在当前线程阻塞等待，直到 future 任务完成并返回 `Result<T, TaskError>`；async 池为 0 时根 future 在 blocking 池运行 |
| `spawn(move future)` | 自由函数 | 在当前任务所属执行器的 async 池创建子任务并返回拥有型 `Task<T>` 句柄；无当前任务或池不可用返回失败句柄 |
| `offload(move job)` | 自由函数 | 在当前执行器的 blocking 池运行 `OnceFn<fun() -> T>` 并返回 `Task<T>`；用于阻塞系统调用 |
| `Task<T>` | 拥有型句柄 | `Future<Result<T, TaskError>>`、`cancel() -> TaskCancelStatus`；析构时若未完成则请求取消并等待/释放，不提供脱离结构化收尾的 `detach` |
| `Scope<T>.withCapacity(capacity)` | 作用域任务组 | `spawn(future)` 绑定子任务，`joinAll()` 按启动顺序交付，`next()` 按完成顺序交付，`cancelRemaining()` 取消剩余任务；离开作用域自动取消并等待所有未交付子任务 |
| `isCancellationRequested()` | 查询 | 读取当前任务的协作取消标记，普通线程返回 `false` |
| `sleepNanos(nanos)` / `timeoutNanos(nanos, move future)` | 定时原语 | 基于执行器 Reactor 时间堆的零额外线程异步休眠与超时包装 |
| `Future`/`Poll`/`Context`/`Waker` | 扩展协议 | 自定义 future 与外部线程唤醒继续可用 |

同步边界只有 `Executor.run`：`spawn` / `offload` 不隐式创建线程池，所有子任务共享当前任务节点的调度器；`TaskError` 只有普通错误值 `SpawnFailed`/`Cancelled`，不按调度时序触发隐藏 fail-fast。

### 5.2 `TaskCell`：每任务一次分配

`std.task` 不在每次 `poll` 时搬移整个 job：每个任务只做**一次**分配，把控制头、结果槽和任务负载放在同一块内存中：

```text
TaskCellHeader { refs: U64, storage: Option<Allocation> }   // 块头，持有整块 Allocation 凭证
Option<Result<T, TaskError>>                                // 结果槽，按结果对齐
AsyncJobPayload<T, F> / BlockingJobPayload<F>               // future/job（异步任务另带 ScopeCompletionState 与 slot 指针）
```

- `Task<T>` 只保存运行时节点指针 `reserved` 与 `TaskCell` 基址 `cell`；失败句柄的 `reserved`/`cell` 为空，`poll` 直接返回 `Ready(Err(SpawnFailed))`，`cancel` 返回 `AlreadyCompleted`。
- 创建时 `refs = 2`：一个归 `Task<T>` 句柄，一个归执行任务的 runtime run 引用；运行时节点只保存 payload 指针，入口通过 `taskCellFromPayload` 反推出 `cell`，不需要额外的 `Shared` 头。
- 任务入口在栈上读出 `Option<F>`，完成后调用 `finishJob`：把结果写入结果槽、设置 Scope slot 的 `COMPLETED` 位并尝试无锁入队，再递减 `liveJobs`、释放 cell 引用；挂起时只把 `Option<F>` 写回 payload 槽，不移动结果槽。
- `Task::poll` / `Executor.run` 在节点完成后一次性取出结果槽（读后写回 `None`）；句柄析构与最后一次 run 引用释放都通过 `releaseTaskCell` 的原子减计数释放整块 cell；最后释放者先析构结果值，再由 `TaskCellHeader.storage` 归还分配。
- `Task<T>` 的 `Future` 实现只调用一次 `runtime.task.registerWaiter`：该调用在同一原子协议内完成“检查完成位—安装 waiter—重查完成位”，返回非零时直接取出结果槽，返回零则进入 `Pending`，避免完成通知与登记竞争丢唤醒，也省去额外的 `isCompleted` 往返。
- `Task.destroy` 只调用一次 `runtime.task.cancel` 请求取消并释放 handle 引用，不再先查询完成位。

### 5.3 `Executor` 与 `Scope`

- `Executor.withWorkerCounts(asyncWorkers, blockingWorkers)` 可分别指定两个池的线程数，至少一个必须非零；`Executor.withWorkerCount(count)` 等价于两个池都为 `count`。任一池为 0 时，对应 `spawn` / `offload` 任务返回失败句柄；零 worker 的调度器不能创建。
- `Executor.run` 在 async 池非空时通过 `runtime.task.spawnLocal` 创建根任务并在调用线程上先 `poll` 一次：若根 future 首次 poll 即完成，直接读取结果返回，不进入 worker 队列也不触碰等待条件变量；仍处于 `Pending` 时节点已处于正确的调度状态，随后按普通任务由 `taskWait` 等待（`taskWait` 先无锁检查完成位，已完成时直接返回）。若根 future 首次 poll 内调用 `spawn`/`offload`/`isCancellationRequested`，TLS 当前任务上下文仍然建立为该根节点，`runNode` 退出时恢复调用线程原有上下文。
- `Executor.run` 在 `asyncWorkers == 0` 时把根 future 直接投递到 blocking 池，因此 blocking-only 配置仍可运行 `async fun` 与 `offload`，但 `spawn` 会以 `SpawnFailed` 拒绝。
- `Scope<T>` 分为父任务独占的 `tasks: Vec<Option<Task<T>>>` 与共享的非泛型 `Shared<ScopeCompletionState>`：子任务只持有共享完成状态和 slot 指针，不接触 `Task<T>`；`Scope` 是独占 view，`spawn`/`next`/`joinAll`/`cancelRemaining`/析构只在父任务内调用，因此 `tasks` 不需要互斥锁，也避免让泛型 `Task<T>` 进入跨线程共享状态。
- `ScopeCompletionState` 使用 chunked slot arena，每个 slot 有原子 `PUBLISHED`/`COMPLETED`/`QUEUED`/`DELIVERED` 状态和 `next` 链接。`spawn` 在投递前先递增 `remaining` 与 `liveJobs`；投递成功返回后把 `Task<T>` 写入父侧任务表并设置 `PUBLISHED`，随后调用 `tryClaimQueue`；子任务 `finishJob` 设置 `COMPLETED` 后也调用同一个 `tryClaimQueue`。只有同时看到 `PUBLISHED` 与 `COMPLETED` 的一方用 CAS 取得 `QUEUED` 并把 slot 压入 MPSC FIFO，解决“子任务在父任务写回 Task 前立即完成”的竞态。
- 完成队列是持久 sentinel + 原子 `tail` + slot `next` 的单消费者 MPSC FIFO；活跃期间 slot 不复用、不释放，因此没有 ABA 和回收竞态。`next()` 通过安全的 `Waker` token 安装/清除 waiter，完成方入队后 `exchange(waiter, 0)` 唤醒；`joinAll` 按 spawn 顺序交付、忽略完成队列中的通知，`next` 按完成顺序交付。
- `liveJobs` 在 `finishJob` 最末尾递减；只有父任务在 `remaining == 0 && liveJobs == 0 && waiter == 0` 的静默点重置 MPSC 与 chunk arena 并复用 slot，避免在子任务仍访问 slot/queue 时清空内存。`cancelRemaining` 与析构只在父任务侧操作未交付任务，析构会取消并等待后才尝试 reset。
- 自由函数 `spawn` 把 `Future` 投递到当前任务调度器的 async 池；`offload` 把 `OnceFn` 投递到当前调度器的 blocking 池。任务入口返回非零表示完成，返回零表示已挂起等待 `Waker.wake` 或取消重新入队。

### 5.4 `Stdin.read` 的统一 offload

`std.io.Stdin.read` 是纯 Zeno `async fun`，不再有专用等待协议或进程级单例调度器：

1. 用 `Shared<StdinReadSlot { buffer: Option<Buffer> }>` 保存 buffer 所有权；`offload` 闭包运行在当前执行器的 blocking 池。
2. 阻塞 worker 从 slot 取出 buffer，调用 `runtime.io.readStdin`，把 buffer 放回 slot 并返回 `StdinReadStatus { status, count }`；唤醒与完成通知完全复用任务节点的统一 waiter/调度协议。
3. async 任务 `await task` 拿到 `Result<StdinReadStatus, TaskError>` 后从 slot 取回 buffer，经 `Vec<U8>::setByteLength` 与 `checkedHostTransfer` 返回 `(Result<USize, IoError>, Buffer)`。
4. 若 `offload` 创建失败，闭包被销毁但原始 `holder` 仍持有 buffer，read 返回 `Err(IoError.Other)` 并交还 buffer；若调用方丢弃未完成的 read future，协程帧清理会同时取消/等待其作用域内的子任务，buffer 不会提前释放。
5. `Vec<U8>` 提供窄接口：`spareCapacityMutBytes` 返回覆盖整个已分配容量的原始可变字节视图，`setByteLength` 在确认 `length <= capacity` 后发布已初始化长度，不暴露 `Vec` 内部存储布局。

## 6. 运行时调度器（`lib/zeno/runtime/src/task.zn`）

调度器完全由纯 Zeno 实现，不依赖 C++ 或宿主线程池，所有导出符号为 `runtime.task.<name>`。

### 6.1 调度器与两个 worker 池

调度器控制块 320 字节，前 64 字节集中热字段（async/blocking worker 数组指针与计数、`refs`、`shutdown`、`workersAlive`、无锁节点 free-list 头、轮转票据 `spin`、slab 元数据）；偏移 128 是生命周期互斥量，偏移 192/200/208 分别是等待记录 chunk 链表、等待记录 free-list 和等待 bucket 互斥量数组指针。等待 bucket 为固定 64 个 bucket，每个 bucket 一把互斥量，节点按其 slab 索引哈希到 bucket；调度器不再有全局等待条件变量。

每个 worker 是独立的 256 字节结构：热字段包括所属调度器、无锁栈头 token、是否停放、池类型和编号（偏移 0–47），另有独立缓存行上的互斥量（64）和条件变量（128），互斥量只用于停放/唤醒慢路径。

- **入队**：`enqueueNode` 先读取该池的 idle 位图（`schedAsyncIdle` / `schedBlockIdle`，覆盖前 64 个 worker）；存在空闲 worker 时优先选择空闲位，否则用原子票据 `schedSpin` 轮转。节点压入目标 worker 的侵入式无锁栈：`workerHead` 与节点 `nodeNext` 存 `(tag << 18) | (index + 1)`，低 18 位是 slab 槽索引，高 46 位是单调 tag；多生产者用 CAS 同时更新 tag，零额外分配且避免 ABA。
- **批次与工作窃取**：每个 worker 有两个同样编码的栈头，生产者压入当前接收栈。只有 owner 切换接收栈：上一批耗尽后，从接收栈取一个节点，若仍有积压便切换，使后续入队不能持续盖住旧批。切换前已开始的入队仍可能落在旧栈；不承诺严格 FIFO。本地为空时按同伴顺序窃取，先试旧批再试接收栈；一次最多取四个节点，第一个直接执行，其余入本地接收栈。
- **自旋/停放/唤醒**：所有队列为空时 worker 先有限自旋最多 `spinBeforePark = 64` 次检查队列与关闭标志，再进入停放慢路径；停放前在该 worker 互斥量下设置 `parked` 原子标志和 idle 位并再次检查队列，避免停放窗口丢任务。`enqueueNodeToWorker` 压栈后若观察到目标 `parked != 0`，才获取目标互斥量清除标志并 signal；关闭时 `wakeAllWorkers` 清除所有 worker 的停放/idle 状态并广播。
- **池隔离**：async 池与 blocking 池各有独立 worker 数组、计数、队列与 idle 位图。`createNode`/`spawnNode` 在目标池计数为 0 时返回空；这保留了 FFI 失败注入语义（`runtime.task.runtimeCreate(2,0)`/`(0,1)` 仍返回有效调度器，线程创建失败时整体清理并返回空）。

### 6.2 任务节点、状态机与节点复用

任务节点 128 字节：

| 偏移 | 字段 | 说明 |
| --- | --- | --- |
| `0` | `state` | 原子状态位：`Queued=1`、`Running=2`、`Completed=4`、`WakePending=8` |
| `8` | `cancel` | 协作取消标记，`isCancellationRequested` 读当前线程 TLS 节点的该字段 |
| `16` | `refs` | 保留字段（owner 引用已统一由 WakeSlot gate 管理） |
| `24` | `waiter` | 至多一个被唤醒目标节点的内部指针，注册时持有 owner 引用 |
| `32` | `next` | 无锁队列 token 或 slab free-list 下一个槽 |
| `40` | `blockWaiters` | 正在 `task.wait` 等待记录上阻塞的线程计数提示 |
| `48` | `kind` | async/blocking 池类型 |
| `56` | `scheduler` | 所属调度器指针 |
| `64` | `entry` / `context` | 任务入口函数指针与上下文 |
| `80` | `poolIndex` | slab 槽索引（所有节点均在 slab 中） |
| `88` | `slotToken` | WakeSlot 句柄 token，用于 owner 引用与 `currentTask` |
| `96` | `waitHead` | 当前节点阻塞等待记录链表头（由 bucket 互斥量保护） |

- **节点 slab**：按 64 个节点一 chunk 分配（最多 4095 chunks，覆盖 262080 个节点；chunks 指针数组 32KB，节点按需分配）；空闲槽通过单字原子栈复用：64 位字中低 18 位存 `index+1`，高 46 位是单调递增 tag，CAS 时同时更新 tag 以规避 ABA；worker 队列与 free-list 共用这套 18/46 位 token 编码。slab 上限或分配失败时任务创建返回空，不再单独回退堆分配节点。
- **状态转换**：`runNode` 以 CAS 清 `Queued` 置 `Running`，调用入口前设置 TLS 当前任务并在返回后恢复先前任务指针（支持 `runNode` 在已有任务调用线程上内联执行）；入口返回非零则 `completeNode`，否则进入 `finishPending`：没有 `WakePending` 时清 `Running` 等待下次唤醒；存在 `WakePending` 时合并为 `Queued` 重新入队。`wakeNode` 对 `Running` 节点只置 `WakePending`，对未运行节点置 `Queued` 并入队，任务不会重复排队。
- **WakeSlot 句柄表与代际 token**：`runtime.task.currentTask` 返回的 `Waker` token 低 32 位是 `slotIndex + 1`，高 32 位是 generation，不再编码节点地址。slot 存放在进程级持久 chunk 表中，目录与 chunk 不释放；gate 原子字放在同一个 CAS 中管理 generation、active、pendingFinalize 和 owners。`wake` 先增加 `wakeReaders` 再校验 active/generation；最后 owner 释放时 CAS 清除 active 并标记 pending，等 `wakeReaders` 归零后由唯一 claim 者归还 node slab、释放调度器引用并将 slot 放回 free-list。generation 即将回绕的 slot 永久退休，避免 ABA。旧 token、调度器销毁后的 token 与任意 `Waker.fromId` 值都只会安全 no-op。
- **完成通知快路径**：`completeNode` 顺序一致地写 `state = Completed`，然后 `atomicExchange(nodeWaiter, 0)` 取走内部 waiter 指针；仅当 `blockWaiters != 0` 时锁定节点所属 bucket，遍历该节点 `waitHead` 的等待记录逐个 signal 其条件变量。无同步等待者的常规完成路径不触碰任何互斥量，也不影响其他节点的等待者。
- **节点级阻塞等待**：等待记录从调度器等待池借用，每条记录带独立条件变量；`taskWait` 先无锁检查完成位，再锁节点 bucket、登记记录、递增 `blockWaiters`、再次检查完成位后等待，完成后在同一把 bucket 锁内移除记录并归还池。`completeNode` 先写完成位再读取计数，等待者在 bucket 锁内完成登记和复查，二者配合保证不丢唤醒；pool 扩容失败或等待失败时安全移除记录并返回错误。
- **无锁 waiter 注册与完成竞争**：`taskRegisterWaiter` 通过 `WakeSlot` gate 校验并增加 waiter 的 owner 引用，得到内部节点指针后安装到 `nodeWaiter`；替换旧等待者时释放旧节点引用。安装后再检查完成位；若完成方已经先取走槽位，只有 CAS `targetWord -> 0` 成功的一侧负责释放这次 retain 的引用，避免双重释放或泄漏。无效或过期 waiter token 视为 0，不进行任何解引用。
- **生命周期**：调度器 `refs` 记录活跃节点数加创建引用；节点释放时先递增 generation，再递减 refs 并触发 `pushFreeNode`，最后一个调度器引用释放时置 `shutdown` 并广播唤醒所有 worker。`workersAlive` 额外持有创建阶段引用，确保创建失败回滚与 worker 退出销毁不会竞争；最后一个 worker 退出时执行 `destroyScheduler` 释放 slab chunks、worker 数组、互斥量/条件变量和调度器本体。

### 6.3 当前调度器查询

`runtime.task.currentScheduler()` 从线程局部当前任务节点读取 `nodeScheduler`；不在任务中时返回空。`std.task` 的 `spawn` / `offload` / `Scope.spawn` 都通过这一个入口找到当前执行器，不再维护进程级单例池，也不再需要调用方传入 `Executor` 句柄。

## 7. 设计取舍与验证

- **单一路径语义**：所有 async 函数使用同一种协程状态机与构造器；future 构造不提前执行函数体，`spawn` 在无任务上下文时稳定返回失败句柄，避免“无 `await` 函数提前求值”导致的结构化边界漏洞。
- **无锁完成与入队快路径**：任务完成不获取调度器级锁；worker 入队、出队、窃取均通过 tagged 无锁栈完成，只有停放/唤醒与目标节点阻塞等待慢路径使用互斥量和条件变量。`taskWait` 对已完成任务直接无锁返回。
- **节点级等待与安全 Waker**：WakeSlot 句柄表把公共 token 与节点地址解耦，旧 token 生命周期安全；阻塞等待使用 per-node waiter 列表、分片 bucket 锁和池化独立条件变量，完成只 signal 目标节点的等待记录，不向整个调度器 broadcast。
- **单次 `TaskCell` 分配**：结果、任务负载和释放凭证在同一块内存，去掉了 `Shared<TaskState<T>>` 的额外头、原子计数和每次 `poll` 的整块 job 搬移；任务入口通过固定偏移直接访问 payload。
- **首 poll 内联 + 双池调度**：`Executor.run` 对 async 根任务先执行本地首 poll，已就绪的根 future 不进入 worker 队列；未就绪时无缝转为普通任务节点。worker 队列用 18/46 位 tagged 无锁栈、idle 位图唤醒与有限自旋，批量窃取吸收长尾。
- **无锁 Scope 完成路径**：`Scope` 的父任务任务表与共享完成状态分离，子任务完成只做原子状态位、MPSC FIFO 入队和 waiter 唤醒，不获取 Scope 互斥锁；chunked slot arena 在静默点复用，支持容量增长与长期复用。
- **统一 offload**：阻塞工作直接进入当前执行器的 blocking 池并复用任务节点 wait/wake/取消协议，`Stdin.read` 不再有独立原子 `ready`/`waker` 协议与进程级常驻池。
- **结构化收尾**：`Task` 句柄析构/取消与 `Scope` 退出均会等待子任务结束；`Executor.run` 是唯一同步根入口，长生命周期服务可复用一个 `Executor` 连续运行多个根任务。

对应测试覆盖：

- `lib/zeno/std/tests/task.zn`：20 项测试覆盖 `Executor.run`、`spawn`/`await`、`offload`、`Scope` 启动顺序/完成顺序/清理取消/`cancelRemaining`、立即完成竞态、容量增长、`joinAll`/`next` 大量任务、静默点复用、每任务取消、阻塞取消、外部 `Waker` 唤醒、分池配置与空池拒绝、96 任务工作窃取压力、无 `await` async 首次 poll 即就绪、并发 8 路 `Stdin.read` offload、任务外 `spawn`/`offload` 失败、`Executor` 复用以及 Executor 销毁后旧 Waker 安全 no-op。
- `lib/zeno/std/tests/sync.zn`：`Condvar.waitTimeout` 纳秒超时接口与绑定校验。
- `lib/zeno/alloc/tests/vec.zn`：`spareCapacityMutBytes` 容量视图与 `setByteLength` 长度发布。
- `tests/runtime/task_sync_smoke.cpp`：并发计数、挂起/唤醒、waiter 注册、取消与释放生命周期、同一节点多阻塞等待者、失效/伪造 Waker token 注册与唤醒、池隔离（async-only 拒绝 `spawnBlocking`，blocking-only 拒绝 `spawn`）、32 任务并发调度与 `runtime.task.currentScheduler()` 任务内/外查询。
- `tests/runtime/run_smoke.sh` 与 `tests/runtime/include/task.h`：同步 `runtime.task.currentScheduler`、`runtime.task.spawnLocal` 符号与 C ABI 声明，`wake`/`registerWaiter` 使用代际 token，移除 `runtime.task.offload`。
- 日常按行为选择 `std` 的 `tests.task.`、`tests.cancellation.`、`tests.sync.` 或 `tests.typedAtomics.`；涉及共享同步协议时运行相关调用方与 runtime 用例。运行时 ABI、工作窃取及宿主唤醒变化另跑原生烟测；自举与全量回归保留在 CI/发布门禁。范围见[测试指南](TESTING.md)。

## 8. 运行时任务 ABI 摘要

| 符号 | 作用 |
| --- | --- |
| `runtime.task.runtimeCreate` / `runtimeCreateWithConfig` | 创建 `(asyncWorkers, blockingWorkers[, ioReactors])` 调度器，至少一个池非零；失败返回空 |
| `runtime.task.timerSchedule` / `timerCancel` / `timerRelease` | 在调度器 Reactor 分片上登记、取消与释放单调时钟定时器 |
| `runtime.task.runtimeRelease` | 释放调用方调度器引用，最后一个引用触发关闭与销毁 |
| `runtime.task.spawn` / `spawnBlocking` | 在对应池创建任务节点并返回 handle 引用；空参数或池为 0 返回空 |
| `runtime.task.spawnLocal` | 在 async 池创建任务节点并在调用线程上执行首次 `runNode`（`Executor.run` 快速路径）；空参数或 async 池为 0 返回空 |
| `runtime.task.wake` | 通过稳定 WakeSlot 句柄表解析 `Waker` 代际 token；对过期、越界、已完成 token 安全 no-op |
| `runtime.task.cancel` | 设置协作取消标记并尝试唤醒；已完成或空返回 1，否则返回 0 |
| `runtime.task.wait` | 等待节点完成；已完成或空参数直接无锁返回，未完成时登记记录并在节点 bucket 内目标唤醒；等待失败返回 1 |
| `runtime.task.isCompleted` | 无锁查询完成位 |
| `runtime.task.registerWaiter` | 通过 WakeSlot gate 取得 waiter 节点 owner 引用并安装；同一原子协议返回是否已完成，竞争与完成竞争下至多成功一次；无效 token 视为无 waiter |
| `runtime.task.release` | 释放节点 owner 引用（归零时清除 slot active，等待在途 wake reader 后归还 node slab 与调度器引用） |
| `runtime.task.currentTask` / `currentCancelled` / `currentScheduler` | 查询当前线程正在执行任务的 WakeSlot 代际 token、取消标记与所属调度器 |

## 9. 通用协作原语：通道、异步加权信号量与级联取消

以下原语（[编译架构优化方案 D0](COMPILER_ARCHITECTURE_PLAN.md#82-标准化能力下沉边界d0) 已落地）均以纯 Zeno 实现在现有 `Executor`、`WakeSlot` 与 `CancellationToken` 之上，不新增运行时调度器 ABI，不依赖地址固定。

- **有界与加权背压通道（`std.sync.Channel<T>`）**：
  - 提供 `Channel<T>.withCapacity(cap)` 与 `withLimits(cap, maxWeight)`（可经 `share()`/`clone()` 多端共享，查 `len`/`isEmpty`/`weight`/`capacity`/`maxWeight`/`isClosed`），支持按元素数和按自定义权重（如字节数）双向背压；同步端提供 `send`/`sendWeighted`/`sendTimeout`/`sendWeightedTimeout`/`trySend`/`trySendWeighted`/`recv`/`recvTimeout`/`tryRecv`/`close`，异步端提供零协程具名 `Future` 形式的 `sendAsync`/`sendWeightedAsync`/`recvAsync`（`ChannelSendFuture<T>`/`ChannelRecvFuture<T>`）。
  - 通道关闭后排空剩余元素再返回 `ChannelRecvError.Closed`，并唤醒所有阻塞或挂起的生产者与消费者；用于替代编译器与服务层各自维护的 `BoundedQueue` 与手写内存队列。
- **异步多许可/加权信号量（`std.sync.AsyncSemaphore` 与 `SemaphorePermit`）**：
  - 与现有单许可阻塞式 OS `Semaphore` 互补，`AsyncSemaphore` 面向异步任务并发准入与字节租约背压：支持 `new(maxPermits)`、`share`/`clone`、`acquire(n)`（异步 `AcquirePermitFuture` 返回拥有型 RAII `SemaphorePermit`，析构自动归还 `n` 个许可）、`tryAcquire(n)`、`acquireBlocking(n)`、`acquireTimeout(n, timeout)`、`addPermits(n)`、`availablePermits`/`maxPermits`/`isClosed`/`close()`；`SemaphorePermit` 支持 `permits`/`split`/`merge`/`forget`/`release`。
  - 采用严格 FIFO 队列防止大请求饿死；请求超过总上限时直接返回 `SemaphoreError.ExceedsLimit` 避免永久挂起；挂起期间若 Future 被丢弃或取消，自动从等待队列摘除并将释放出的许可公平接力唤醒后续等待者，杜绝许可泄漏或队头死锁。
- **层级取消令牌与取消组合器（`std.task`）**：
  - `CancellationToken.child(self) -> CancellationToken` 创建无环级联子令牌：父令牌取消时自动级联取消全部子令牌，子令牌独立取消不影响父令牌或兄弟令牌；子令牌句柄释放时自动从父节点解绑（且 `CancelledFuture` 析构自动摘除已注册 waker），避免长生命周期根令牌内存累积。
  - `withCancellation<T, F: Future<T>>(token: CancellationToken, move future: F) -> WithCancellationFuture<T, F>`（返回 `Result<T, CancelledError>`）与 `select2<A, B, FA: Future<A>, FB: Future<B>>(move first: FA, move second: FB) -> Select2Future<A, B, FA, FB>`（返回 `Either<A, B>`）采用栈内联具名 `Future` 结构体实现，稳态零额外堆分配；任一分支完成或取消触发时，另一未完成 Future 按普通作用域规则安全析构。
