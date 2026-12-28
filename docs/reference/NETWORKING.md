# 网络子系统设计与契约

本文档是 Zeno 标准库网络子系统的权威设计规范与实现契约，涵盖分层架构、值类型表示、运行时反应堆（Reactor）与平台抽象层（PAL）、同步/异步 I/O 模型、定时器、DNS 解析以及跨平台行为边界。

## 1. 分层架构与职责边界

网络能力按 Zeno 四层标准库架构严格分层：

| 层级 | 模块 | 能力边界 | 关键类型与职责 |
| --- | --- | --- | --- |
| `core` | `core.net` | `freestanding`、无堆分配、无宿主依赖 | `Ipv4Addr`、`Ipv6Addr`、`IpAddr`、`SocketAddrV4`、`SocketAddrV6`、`SocketAddr`、`AddrParseError`；零分配解析、RFC 5952 格式化、地址属性判断 |
| `runtime` | `runtime.net`、`runtime.task`、`runtime.sys.*` | 纯 Zeno 宿主运行时，固定 C ABI 边界 | `NetSocket` 不透明单元、`SocketSlot` 代际句柄表、每执行器多路 Reactor 分片（kqueue / epoll / IOCP）、时间堆定时器、OS 套接字/DNS PAL |
| `std` | `std.io`、`std.task`、`std.buffered`、`std.net` | 面向宿主程序的安全所有权 API | `IoError` 网络错误扩展、`AsyncReader`/`AsyncWriter`、执行器 `ioReactors` 与 `Executor.singleThread()`、`CancellationToken`、`sleepNanos`/`timeoutNanos`、`AsyncBufReader`/`AsyncBufWriter`/`asyncCopy`、`TcpSocket`/`UdpSocketBuilder`、`TcpListener`/`TcpStream`/`TcpReadHalf`/`TcpWriteHalf`、`UdpSocket`（含批量收发）、`UnixListener`/`UnixStream`/`UnixDatagram`、`KeepaliveConfig`、`NetworkMetrics`、`Resolver`（TTL 缓存 + singleflight）/`connectHostTimeout` |

### 范围边界

- `std.net` 负责地址表示、系统 DNS 解析与 L3/L4 传输（TCP、UDP、Unix Domain Socket）。
- TLS、HTTP、WebSocket 等上层协议通过 `std.io.AsyncReader` / `AsyncWriter` 或 `Reader` / `Writer` 组合实现，不侵入套接字核心与运行时调度器。
- `runtime.io.poll` 继续服务于普通文件与命名管道探询；高性能异步套接字统一走 `runtime.net` 与调度器内置 Reactor，异步套接字操作不通过 `blocking` 线程池 offload 模拟。

---

## 2. 核心设计审查与架构取舍

相较于常见朴素异步网络方案，Zeno 网络子系统在审查多组替代方案后确立以下关键架构决策：

### 2.1 叶子 I/O Future 采用零堆分配具名结构体，而非 `async fun`

- **问题**：Zeno 对所有 `async fun` 统一降级为 `llvm.coro.*` 协程状态机，每次调用都会在堆上分配 `AsyncFuture` 协程帧。如果 `TcpStream.read` / `write` 直接定义为 `async fun`，每次收发都会产生一次额外堆分配，违背稳态零分配目标。
- **决策**：所有叶子网络操作（`connect`、`connectTimeout`、`accept`、`read`、`readAppend`、`readExact`、`write`、`writeAll`、`writeAllVectored`、`recv`、`send`、`recvFrom`、`sendTo`、`sleep`、`timeout`、`cancelled`、`asyncCopy`）均作为普通函数返回**栈/调用方协程帧内联的具名 `Future` 结构体**（如 `TcpAcceptFuture`、`TcpConnectFuture`、`TcpConnectTimeoutFuture`、`SocketReadFuture`、`SocketReadAppendFuture`、`SocketReadExactFuture`、`SocketWriteFuture`、`SocketWriteAllFuture`、`SocketWriteAllVectoredFuture`、`UdpRecvFromFuture`、`UdpSendToFuture`、`UnixAcceptFuture`、`UnixConnectFuture`、`SleepFuture`、`TimeoutFuture`、`CancelledFuture`、`AsyncCopyFuture`）。
- **收益**：在 `async fun` 中 `await stream.read(move buf)` 时，Future 直接内联于调用方协程帧中；同时 `std.net.SocketHandle` 仅持有单个 `CPointer<U8>`（8 字节）并将读写超时直接原子内嵌在 `NetSocket` 单元内（每 socket 严格 1 次分配），配合所有权移动 `Buffer` 实现**稳态每 op 0 次堆分配、0 次额外缓冲区拷贝**。
- **接口组合**：`std.io.AsyncReader` / `AsyncWriter` 采用零分配轮询接口（`pollRead` / `pollWrite` / `pollFlush` / `pollShutdown`），使未来 TLS/HTTP 编解码适配器也能在不产生中间协程分配的前提下直接包装任意异步流。

### 2.2 平台 I/O 多路复用后端选型与取舍

| 平台 | 选用后端 | 备选方案对比与取舍说明 |
| --- | --- | --- |
| **macOS** | `kqueue`（`EVFILT_READ` / `EVFILT_WRITE` + `EV_CLEAR` 边缘触发、`EVFILT_USER` 跨线程唤醒、`SO_NOSIGPIPE`） | 最优原生后端。套接字在首次注册时一次性同时挂载读写边缘事件，稳态收发不产生额外的 `kevent` 注册系统调用；每个 Reactor 分片预分配可复用缓冲区，单次 `kevent` 批量收割最多 128 条事件且零栈清零开销。 |
| **Linux** | `epoll`（`epoll_create1(EPOLL_CLOEXEC)` + `EPOLLET \| EPOLLIN \| EPOLLOUT \| EPOLLRDHUP`、`eventfd`、`accept4(SOCK_NONBLOCK \| SOCK_CLOEXEC)`、`MSG_NOSIGNAL`） | **为什么不以原始 `io_uring` 作为当前主路径**：(1) 纯 Zeno 运行时无 `liburing` 依赖，原始 `io_uring` 系统调用涉及随内核演进的环形内存结构布局与内存屏障；(2) 容器与 CI 沙箱（如 seccomp 默认策略）常禁用 `io_uring_setup`；(3) 最关键的是 `io_uring` 的 Proactor 模式在 Future 被同步 `drop`（取消）时内核仍持有用户缓冲区指针，若不引入额外内核取消等待或中转缓冲池会引发释放后写入（UAF）。边缘触发 `epoll` 配合 `SocketSlot` 代际句柄表与就绪标志双检支持 O(1) 原子取消、零缓冲锁定、每挂起 1 次 syscall 与零稳态 `epoll_ctl` 开销。`ReactorBackend` 契约保留清晰分层，后续可在提供注册缓冲池后再按需加入可选 `io_uring` 后端。 |
| **Windows** | **IOCP**（`CreateIoCompletionPort` + `GetQueuedCompletionStatusEx` 批量收割 + `PostQueuedCompletionStatus` 唤醒 + `CancelIoEx` 取消 + `AcceptEx` / `ConnectEx` / `WSARecv` / `WSASend` / `WSARecvFrom` / `WSASendTo`） | **避免 `select`/`WSAPoll` 热路径**：`select` 受 `FD_SETSIZE` 限制，`WSAPoll` 扩展性与连接错误语义存在已知缺陷。本设计全部采用公开、文档化的 Win32/Winsock2 IOCP API（不使用未公开 `NtDeviceIoControlFile` / `AFD_POLL`）：(1) 所有套接字设 `FIONBIO = 1`，热路径优先执行非阻塞 `recv`/`send`/`accept`/`recvfrom`/`sendto`，就绪时零 IOCP 往返；(2) TCP `read` 遇到 `WSAEWOULDBLOCK` 时投递**零字节 `WSARecv`**，只借 IOCP 触发可读通知而不锁定用户缓冲区，唤醒后直接非阻塞读入调用方 `Buffer`；(3) `accept`/`connect` 与处于背压/挂起中的 `WSASend`（64 KiB 懒分配中转缓冲）/`WSARecvFrom`/`WSASendTo` 使用内嵌于 `NetSocket` 的 `OVERLAPPED` 槽与双引用计数（`sockRefs` 控制同步关句柄，`sockTotalRefs` 保护在途重叠 I/O 至 IOCP 完成包收割完毕）及 `opCancelling` 取消状态机，彻底杜绝 UAF、双重释放与取消后槽位错乱。 |

### 2.3 懒启动每执行器多 Reactor 分片与定时器集成

- **不复用 blocking 池**：异步套接字不占用 `blocking` 线程池，而是直接隶属于 `Executor` 的调度器。
- **懒初始化**：纯计算型 `Executor` 不预先创建 Reactor 线程或内核事件句柄；仅当首次有异步套接字注册或定时器调度时，才通过双检原子状态与调度器生命周期锁惰性初始化 `ioReactors` 个 Reactor 分片（默认 `1`，可通过 `Executor.withConfig` / `Executor.withIoReactors` 配置）。
- **分片与无全局锁**：
  - 套接字创建后在首次异步轮询时通过原子轮询计数器绑定到某个 Reactor 分片；`TcpListener` 接受的每个子连接按全局分片轮询独立分配分片，天然将连接负载均衡到所有 Reactor。
  - 每个 Reactor 分片拥有独立 OS 事件句柄、独立跨线程唤醒通道、独立预分配事件缓冲区、独立最小堆定时器与分片局部锁，且在无到期定时器时完全跳过定时器锁与时钟系统调用；`poolStop` 与 `poolNextRoundRobin` 按 64 字节缓存行隔离，热路径跨分片零锁竞争。
  - 调度定时器时，仅当新截止时间早于当前分片已知的 `earliestDeadline` 才触发跨线程唤醒系统调用，避免高频超时注册导致的唤醒风暴。
- **调度与定时器优化**：
  - **单线程内联 Reactor 模式**（`Executor.singleThread()` / `runtime.task.runtimeCreateSingleThread`）：当低延迟小消息服务无需多线程窃取时，异步任务与 OS Reactor 轮询在同一线程内联交替执行，同线程网络收发零跨线程唤醒；仅来自 `blocking` 线程池（如 DNS offload）或外部线程的唤醒才触发内核级唤醒事件。
  - **分片定时器对象池**：`runtime.reactor` 维护 16 桶分片无锁/细粒度 `TimerEntry` 空闲池（容量上限 1024），高频 `sleep()` / `timeout()` 在稳态下零堆分配。
  - **只读可观测性**：`std.net.networkMetrics()` / `runtime.net.metricsSnapshot` 提供进程级无锁原子指标快照（活跃 socket 数、Reactor 分片数、poll 批次、派发事件数、活跃定时器数、定时器池命中/未命中）。
- **统一收尾**：调度器最后一个引用释放置位 `schedShutdown` 时，向所有已启动的 Reactor 分片发送唤醒信号；Reactor 线程清理全部挂起定时器、释放 OS 事件句柄并同 worker 一道通过 `schedWorkersAlive` 计数协同回收调度器，绝不泄漏线程或句柄。

### 2.4 `SocketSlot` 代际句柄表（消除 Reactor 事件与同步关闭的 UAF 竞态）

- 为保证用户显式 `close()` 或析构 `TcpListener`/`TcpStream` 时内核描述符**同步关闭**（避免测试中出现端口释放延迟或迟到 FIN），但同时防止 Reactor 线程在处理已由 `kevent`/`epoll_wait` 返回的事件批次时访问已释放的 `NetSocket` 内存，运行时借鉴 `runtime.task` 的 `WakeSlot` 机制为 `NetSocket` 维护进程级持久分块 `SocketSlot` 表：
  - 内核事件 `udata` / `epoll_data.u64` / IOCP key 仅保存 64 位 `(generation << 32) | (slotIndex + 1)` 令牌，不直接保存裸指针。
  - Reactor 分发事件前先递增槽位 `readers` 计数再校验 `active` 位与 `generation`；关闭阶段原子清除 `active` 位并等待 `readers` 归零后才回收 `NetSocket` 内存与槽位，实现同步关句柄与无锁事件分发的严格内存安全。

### 2.5 同步与异步统一的非阻塞底层套接字

- 运行时创建的原生套接字统一启用非阻塞模式与 `CLOEXEC` / `WSA_FLAG_NO_HANDLE_INHERIT` 以及 `SO_NOSIGPIPE` / `MSG_NOSIGNAL`。
- 异步路径遇 `WouldBlock` 时向所在 Reactor 注册方向槽位并返回 `Pending`；`try*` 非阻塞接口直接返回 `Err(IoError.WouldBlock)`。
- 同步 `*Blocking` 接口先执行非阻塞尝试（热数据 1 次系统调用完成），仅在返回 `WouldBlock` / `EINPROGRESS` 时退回单句柄同步等待（POSIX `poll`，Windows `select`），并统一支持 `readTimeout` / `writeTimeout` / `connectBlockingTimeout`。因此同一套接字可在同步上下文（不启动任何 Reactor）与 `Executor` 异步上下文之间自由迁移。

### 2.6 DNS 解析与 Happy Eyeballs

- **数字地址零系统调用**：`lookupHost`、`lookupHostBlocking`、`Resolver.resolve`、`Resolver.resolveBlocking`、`connectHost` 与 `connectHostBlocking` 在输入为合法 IPv4/IPv6 字面量时直接通过 `core.net.IpAddr.parse` 构造结果，不触发阻塞池投递或系统调用。
- **主机名解析**：通过 `getaddrinfo` 保持宿主 NSS、`/etc/hosts`、mDNS 与系统缓存语义；异步入口通过 `std.task.offload` 在当前执行器的 `blocking` 池运行，不阻塞 async worker。
- **无全局锁显式有界缓存与 Singleflight**：提供显式 `Resolver` 对象（按主机名去重缓存，自带分实例 `Mutex`、可配置 TTL 与最大容量上限及过期清扫，支持 `Resolver.withCapacity`、`Resolver.connect`/`connectBlocking`/`connectTimeout`），并对并发同主机异步解析实施非阻塞 singleflight 请求合并，不引入进程级全局 DNS 锁。
- **多地址并发竞速**：`connectHost` / `connectHostBlocking` 将解析结果按 IPv6/IPv4 交错重排（RFC 8305 风格 `orderAddressesHappyEyeballs`）；异步版本通过零协程 `HappyEyeballsConnectFuture` 以 `250ms` 交错间隔**并发竞速**发起连接（保留在途主连接，避免误杀高 RTT 健康连接），首个成功连接胜出并自动取消释放其余候选连接。

---

## 3. 已实现能力与后续扩展

### 3.1 当前已完整实现

- **`core.net`**：`Ipv4Addr`、`Ipv6Addr`、`IpAddr`、`SocketAddrV4`、`SocketAddrV6`、`SocketAddr`、`AddrParseError`；零分配解析与 RFC 5952 格式化、IPv4/IPv6 分类属性与映射转换、`Eq`/`Ord`/`Hash`/`Format`/`Debug`。
- **`runtime.task` Reactor 与定时器扩展**：
  - `runtime.task.runtimeCreateWithConfig(asyncWorkers, blockingWorkers, ioReactors)`、`runtime.task.runtimeCreateSingleThread(blockingWorkers)`
  - `runtime.task.timerCreate`、`timerCreateOn`、`timerPoll`、`timerCancel`、`timerRelease`（含 16 桶分片 `TimerEntry` 对象池）
  - 调度器惰性 Reactor 生命周期与关停协同回收。
- **`runtime.net` C ABI 与跨平台 PAL**：
  - 固定布局 `RuntimeNetAddr`、`RuntimeIoVec`、`RuntimeDnsAddrList`、`RuntimeUdpPacket`、`RuntimeNetMetrics`、`SocketSlot` 代际安全句柄表与内嵌 `NetIoOp` 状态机。
  - macOS `kqueue`、Linux `epoll`、Windows `IOCP` 三平台原生后端；进程级一次性 `WSAStartup` 与动态 Winsock2 解析保证自举种子兼容。
  - 非阻塞套接字创建、选项配置、TCP Keepalive 参数（Darwin `TCP_KEEPALIVE`/Linux `TCP_KEEPIDLE`/Windows `SIO_KEEPALIVE_VALS`）、零拷贝 `sendFile`（Darwin/Linux 原生 `sendfile`，Windows 保持文件游标不变的分块回退）、批量 UDP 收发（Linux 原生 `recvmmsg`/`sendmmsg`，Darwin/Windows 单 FFI 批量循环回退）、TCP/UDP/Unix stream & datagram（Windows 显式返回 `Unsupported`）、向量写 `writeVectored`、同步等待、`getaddrinfo` DNS 解析与只读 telemetry 快照 `metricsSnapshot`。
- **`std.io` / `std.task` / `std.buffered` / `std.net`**：
  - `std.io.IoError` 网络错误变体与 `AsyncReader` / `AsyncWriter`。
  - `std.task.Executor.withConfig` / `withIoReactors` / `singleThread` / `singleThreadWithBlocking`、`CancellationToken` / `CancelledFuture`、`sleepNanos`、`timeoutNanos`、`TimeoutError`。
  - `std.buffered`：`AsyncBufReader<R: AsyncReader>`（`readChunk`/`readExact`/`readUntil`/`readLine`）、`AsyncBufWriter<W: AsyncWriter>`（基于 `pollWriteVectored` 的溢出合并写）、零协程 `asyncCopy`。
  - `std.net`：预绑定构造器 `TcpSocket` / `UdpSocketBuilder`、`TcpListener`（含 `tryAcceptBatch` / `acceptWithBackoff` EMFILE 防护）、`TcpStream` / `TcpReadHalf` / `TcpWriteHalf`（含 `intoSplit`/`reunite`/`readAppend`/`readExact`/`writeAllVectored`/`setKeepaliveConfig`/`sendFileBlocking`）、`UdpSocket`（含多播与 `tryRecvBatch`/`trySendBatch` 批量收发）、`UnixListener`、`UnixStream`、`UnixReadHalf`、`UnixWriteHalf`、`UnixDatagram`、`KeepaliveConfig`、`NetworkMetrics` / `networkMetrics()`、`Shutdown`、`Resolver`（TTL 缓存 + singleflight + `connect`/`connectTimeout`）、`lookupHost`、`lookupHostBlocking`、`connectHost`、`connectHostTimeout`、`sleep`、`timeout`、统一套接字选项。

### 3.2 预留后续演进方向

- **Linux `io_uring` 可选加速后端**：在引入稳定注册缓冲池协议后，通过 `ReactorBackend` 接入 `io_uring` multishot 与文件异步 I/O，保留 `epoll` 作为容器受限环境回退。
- **上层协议包**：基于 `std.io.AsyncReader` / `AsyncWriter`、`std.buffered.AsyncBufReader` / `AsyncBufWriter` 与 `std.net` 构建独立的 TLS、HTTP/1.1/2 与 WebSocket 包。

---

## 4. 运行时网络 ABI 摘要

| 符号前缀 | 职责 |
| --- | --- |
| `runtime.net.socketCreate` / `socketCreateUnix` / `socketPair` / `socketPairDgram` / `socketRetain` / `socketRelease` / `socketClose` | 套接字分配、引用计数、同步关句柄与释放 |
| `runtime.net.socketBind` / `socketListen` / `socketAccept` / `socketConnect` / `socketShutdown` / `socketWaitReady` | 连接建立、监听、接受、半关闭与同步等待 |
| `runtime.net.socketRead` / `socketWrite` / `socketWriteVectored` / `socketSendFile` / `socketRecvFrom` / `socketSendTo` / `socketRecvBatch` / `socketSendBatch` | 同步/非阻塞数据、零拷贝文件传输与批量数据报收发（`flags = 1` 支持 peek） |
| `runtime.net.socketPollRead` / `socketPollWrite` / `socketPollWriteVectored` / `socketPollAccept` / `socketPollUnixAccept` / `socketPollConnect` / `socketPollRecvFrom` / `socketPollSendTo` / `socketCancelOp` | 统一操作级异步 I/O 与 Waker 登记/取消 |
| `runtime.net.socketSetOption` / `socketGetOption` / `socketSetKeepaliveConfig` / `socketLocalAddr` / `socketPeerAddr` / `socketTakeError` / `socketJoinMulticastV4` / `socketLeaveMulticastV4` / `socketJoinMulticastV6` / `socketLeaveMulticastV6` | 集中式套接字选项（含 Keepalive 参数、linger 与内嵌原子超时）、地址查询与多播组成员管理 |
| `runtime.net.socketUnixBind` / `socketUnixConnect` / `socketUnixAccept` / `socketUnixLocalAddr` / `socketUnixPeerAddr` / `socketUnixSendTo` / `socketUnixRecvFrom` | Unix Domain Socket 流式与数据报生命周期（Windows 返回 `Unsupported`） |
| `runtime.net.resolveHost` / `dnsListFree` / `metricsSnapshot` | 系统 DNS 解析、结果释放与只读网络/反应堆遥测快照 |
| `runtime.task.runtimeCreateWithConfig` / `runtimeCreateSingleThread` / `timerCreate` / `timerCreateOn` / `timerPoll` / `timerCancel` / `timerRelease` | 多 Reactor 与单线程内联调度器及池化时间堆定时器 |

---

## 5. 网络基准套件与按改动面触发

网络子系统在所属包内以一等 `benchmark` 声明与内建 `std.bench.Bencher` 提供基准套件（零 `main.zn`、零外部包路径依赖、不进入生产构建与 `Zeno.api`）；**CI 不执行任何计时基准**（仅在受影响包变更时执行零计时开销的 `zeno check <pkg> --benchmark` 编译检查）：

- **`std` 包内置基准套件**（`lib/zeno/std/benchmark/net.zn`，经 `zeno benchmark lib/zeno/std --filter net` 直接构建与运行，终端直接输出中位数、MAD 与吞吐；加 `--save <dir>` 可写出 `zeno.bench.report/1` 供 `zeno benchmark compare/promote` 使用）：
  - `benchmark.net.addrParseV4`、`benchmark.net.addrParseV6`（零分配 `core.net.SocketAddr.parse`）
  - `benchmark.net.tcpPingPongBlocking`（TCP 回环 `TCP_NODELAY` 同步往返延迟）
  - `benchmark.net.tcpPingPongAsyncInline`（`Executor.singleThread()` 单线程内联 Reactor 异步往返延迟与 `Buffer` 复用）
  - `benchmark.net.tcpPingPongAsyncMt`（`Executor.withConfig(2, 1, 2)` 多 Reactor 异步往返延迟）
  - `benchmark.net.tcpThroughput64k`（TCP 回环 64 KiB 流式吞吐）
  - `benchmark.net.udpBatchLoopback`（UDP 回环 8 包 `trySendBatch`/`tryRecvBatch` 批量收发）
  - `benchmark.net.timerPoolCycle`（单线程内联 Reactor 高频定时器池复用周期）
- **运行时 C ABI 基准**（`tests/runtime/net_bench.cpp`，本地按需经 `tests/runtime/run_smoke.sh --bench-only --benches net_bench` 运行）：
  - 直接测量 `runtime.net` / `runtime.task` C ABI 下的内联 Reactor RTT、多 Reactor RTT、UDP 8 包批处理以及 16 桶分片定时器池命中率（校验 `timer_pool_hits > 0`）。
