# `lib/zeno/core/` 核心库

`core` 是不依赖操作系统和堆分配的基础层，定义其他内建库和所有 Zeno 程序共同依赖的语言级抽象。

## 负责什么

- **语言基础类型**：`Option`、`Result`、`Ordering`、标记接口与比较/哈希/克隆/迭代/错误转换等核心 trait。
- **视图与容器语义**：`Array`、`Table`、`Slice`、`MutSlice`、`Text`、`Bytes` 的公共操作、UTF-8 与字节处理以及排序。
- **纯计算能力**：字符分类与数值解析、哈希算法、十六进制与 Base64 编码、流式格式化与调试输出、零分配 JSON 词法与事件模型，以及无堆 IP/套接字地址解析与格式化（`net`）。
- **资源与底层接口**：分配器契约与区域分配、尺寸/对齐/替换等内存原语、FFI 类型、裸指针原语、panic/oom 入口，以及执行器无关的异步 `Future` 抽象。

本包行为优先在 `tests/` 回归，例如 `zeno test lib/zeno/core --filter tests.encoding.`。跨模块范围见[测试指南](../../../docs/reference/TESTING.md)。

## 设计原则

- 保持 `freestanding`：不隐式分配，不依赖 `alloc` 或 `std`；显式使用分配器的接口只定义契约，不绑定具体运行时。
- 区分纯 Zeno 实现与编译器降级声明：前者直接维护行为，后者必须与编译器的类型布局、指令生成和常量规则匹配。
- 切片与文本的长度、边界和索引契约要能被效果系统与证明器使用；修改这些契约会影响下游优化与安全检查。
- 对外暴露的视图操作明确来源与失效关系，不能把视图伪装成可独立拥有的值。

模块 API 与语义见 [reference/STDLIB.md](../../../docs/reference/STDLIB.md)，语言基础类型规则见 [reference/SPEC.md](../../../docs/reference/SPEC.md)。
