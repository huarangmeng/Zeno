# 并发与异步

## 跨线程的值

`Send` 允许所有权跨线程转移，`Sync` 允许并发只读访问。只有可逸出类型能交给独立线程或独立任务，视图只能交给证明在其来源有效期内收尾的作用域任务。容器按其内容和分配器决定能力；未来的 `ThreadLocalAllocator` 不允许分配的容器跨线程转移，当前它不实现 `Allocator`。`Shared<T>` 跨线程使用要求 `T` 同时满足两者。裸地址、线程局部资源和含 `Interior<T>` 的类型不能自动得到跨线程能力，人工承诺须经 `trust impl` 和清单的 `threadSafety` 审计。

`Thread.spawn`、`ThreadHandle.join`、`Runtime.spawn`、`Task.spawnBlocking`/`cancel`/`detach`/`blockOn` 与 `TaskGroup` 均已接通。每个运行时持有独立的固定 async/blocking worker 池；任务控制块以每任务原子状态、侵入式就绪队列和引用计数管理，唤醒与取消均为 O(1) 操作，取消标记通过线程局部当前任务指针查询。

```zeno
use std.thread.{Thread, ThreadError}

pub fun count(move data: Buffer) -> Result<USize, ThreadError> {
    let worker = Thread.spawn(|| [move data] { data.len() })?
    return (move worker).join()
}
```

独立线程消费工作闭包，闭包和返回值都必须满足 `Escapable + Send`。启动失败时被接收的工作项仍要销毁一次。线程句柄独占一次收尾权，`join` 等待完成并交付结果。正常收尾使工作线程的写入对等待方可见。系统等待失败后仍持有的原生句柄由包装层处理。不可静默遗失线程或二次释放。

## 共享写入

- `Mutex<T>.lock()`（与非阻塞 `tryLock()`）返回内建守卫视图 `MutexGuard<T>`（来源为 `self`），正常离开作用域、提前 `return`、失败传播 `?`、`break`/`continue` 均按词法清理顺序自动解锁，也可通过 `MutexGuard.unlock(move guard)` 显式提前解锁。
- `MutexGuard<T>` 自动投影内部 `T` 的字段和借用接收者的方法（`let` 绑定只读，`var` 绑定唯一可写），整体赋值或显式区分使用 `.value`。投影不转移载荷的所有权。`MutexGuard<T>` 是来源屏障：经 `guard` 派生的视图或借用只能锁住局部 `guard`，不能穿透继承 `Mutex`，因此无法逃出解锁边界。`MutexGuard<T>` 禁止跨越 `await` 挂起点（E0507），结构性保证禁止持锁挂起。
- 使用 `Mutex.new`、`Mutex.tryNew` 和 `Atomic.new` 初始化同步对象；`MutexGuard` 只能由成功的加锁操作获得。这三种类型不能用结构体字面量构造。
- `Mutex.new` 在宿主互斥量创建失败时终止程序；在受保护值的存储分配失败时，先释放已创建的宿主互斥量，再按根包配置的 OOM 策略处理。`Mutex.tryNew(move value)` 在任一阶段失败时返回 `Err(value)`，由调用方重新取得原值的所有权；成功时返回 `Ok(mutex)`。
- `Atomic<U64>` 的 `load`、`store`、`fetchAdd`、`fetchSub`、`exchange` 和 `compareExchange` 都采用顺序一致性。读改写操作返回观察到的旧值；`compareExchange` 还返回比较是否成功。接口通过只读接收者操作内部状态，见 [内部可变性](SAFETY.md)。
- `Once.call` 可能等待其他调用者完成初始化。`CFunction` 的签名不记录回调效果，因此调用保守地计入初始化器可能产生的 `Alloc`、`Panic` 和 `IO` 效果。
- 同步操作计入 `Sync` 效果，经只读接收者修改内部状态计入 `State`。`@Pure` 禁止两者。可能等待的锁、`join`、`blockOn` 和隐式同步收尾计入 `Block`，无法满足 `@NoBlock`。

## Future 与 async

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

异步函数降低为可挂起/恢复的状态机：`await` 返回 `Pending` 时保存当前状态并让出，外部调用 `Waker.wake` 后执行器重新轮询并从原挂起点恢复；`Stdin.read` 通过宿主标准输入入口执行。`Context` 和 `Waker` 由执行器提供，调用方不能用结构体字面量构造。

- `async fun f(...) -> T` 的调用不执行函数体，而是返回一个实现 `Future<T>` 的匿名状态机类型。返回来源按普通函数规则：借用了参数的 future 是视图，默认来源是全部借用参数，可以用 `from` 收窄。`async fun` 的效果由函数体推导，在 `poll` 时发生。
- `await` 是前缀运算，只能出现在 async 函数体内：`let (result, buf) = await stream.read(move buf)`。紧跟在 `await` 操作数末尾的 `?` 绑定在 `await` 外层，`await fetch(url)?` 等价于 `(await fetch(url))?`，先等待再传播失败。
- 挂起点保存存活值、初始化状态和下一状态，不隐式启动线程或装箱。状态机可以自由移动，因此**不引入地址固定**：async 函数体不能在 `await` 两侧持有指向自身局部变量的视图或借用，也不能跨 `await` 持有 `MutexGuard<T>`（E0507）。需要跨挂起点使用的缓冲区通过所有权传递，IO API 采用完成式签名，如 `read(mut self, move buffer: Buffer) -> (Result<USize, IoError>, Buffer)`，操作结束后把缓冲区交还调用者。
- 丢弃一个未完成的 future 即在其当前挂起点取消：状态机按普通作用域规则清理已初始化的值，不再继续执行。`destroy` 不能挂起，需要异步收尾的资源提供显式的 `async fun close(move self)`。
- 跨线程推进的 future 要求自身可逸出，并且所有跨挂起点的存活值满足 `Send`。不能证明安全的唯一访问不得跨挂起点。

## 运行时、任务与取消

运行时由应用显式创建，按需链接，内部状态由 `Interior<T>` 承载，因此 `spawn` 和 `blockOn` 经只读接收者调用。`Runtime.withWorkerCount(count)` 创建固定数量的 async worker 与 blocking worker；每个任务拥有独立的原子状态和取消标记，`Waker.wake` 直接定位对应任务节点入队，`isCancellationRequested` 通过线程局部当前任务指针 O(1) 查询。`runtime.spawn(future)` 接收满足 `Escapable + Send` 的 future，返回 `Task<T>`。`Task<T>` 本身实现 `Future<Result<T, TaskError>>`，可以在 async 函数中 `await task?`，也可以在同步代码中 `runtime.blockOn(task)`。`spawnBlocking` 把 `OnceFn` 放到阻塞 worker 池执行。

任务组拥有尚未交付的任务。`cancel` 只发出请求，任务在下一个挂起点观察请求，以普通 future 取消的方式清理退出。任务完成与取消竞争只允许交付一次终态，未提取的结果只销毁一次。丢弃 `Task<T>` 句柄等同于请求取消，运行时负责收尾。独立任务显式 `detach` 后仍由运行时负责收尾。组退出时先请求取消、再等待。`TaskGroup<T>` 是借用运行时的视图：任务组持有尚未交付的子任务，完成时通过每个任务组的完成队列记录索引并唤醒等待者，`joinAll` 按启动顺序交付结果，`next` 按完成顺序交付结果；取消与作用域退出路径等待任务收尾，未提取或已取消的结果只销毁一次。不得释放仍被任务引用的存储。
