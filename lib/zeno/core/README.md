# core

[核心声明](src) 包含值与视图、字符与文本解析、结果类型、运算符与常用接口、格式化、确定性内容摘要 `Sha256`、`Future`、分配器接口、布局与内存原语（`swap`/`replace`/`Interior<T>`）和外部类型。无堆及宿主依赖。签名和预导入规则见 [标准库](../../../docs/reference/STDLIB.md)。

模块行为测试在 [tests/](tests/)；本地选测命令及跨包改动的验证范围见[测试指南](../../../docs/reference/TESTING.md#标准库日常改动按行为选测)。
