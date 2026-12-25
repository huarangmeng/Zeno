# alloc

[拥有容器](src) 提供明确的分配和释放边界。分配器是容器的类型参数，默认为 `GlobalAllocator`，`In` 后缀的构造器按值接收分配器句柄。元素借用、可写视图、借用键查找和区域规则见 [安全规范](../../../docs/reference/SAFETY.md)。

模块行为测试在 [tests/](tests/)；本地选测命令及跨包改动的验证范围见[测试指南](../../../docs/reference/TESTING.md#标准库日常改动按行为选测)。
