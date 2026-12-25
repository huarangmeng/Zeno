# std

[宿主库声明](src) 提供同步与异步 IO、缓冲流与内存游标（`buffered`）、文件系统与路径（`fs`/`path`）、进程与环境（`env`/`process`）、时间（`time`）、线程、同步和显式任务运行时。具体操作能否使用取决于 [目标配置](../../../docs/reference/MANIFEST.md) 和 [并发约束](../../../docs/reference/CONCURRENCY.md)。

模块行为测试在 [tests/](tests/)；本地选测命令及跨包改动的验证范围见[测试指南](../../../docs/reference/TESTING.md#标准库日常改动按行为选测)。
