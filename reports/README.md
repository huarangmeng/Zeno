# 实验与测量证据

这些结果属于报告中注明的源码版本、平台和测量条件。验收规则见[性能手册](../reference/PERFORMANCE.md)，不要把单次结果当作语言或工具链承诺。

| 研究问题 | 分析与证据 |
| --- | --- |
| Dev 构建时间花在哪里？ | [初测](compile-latency-study.md) · [样本](compile-latency-samples.json) · [复测](compile-latency-followup.md) · [复测样本](compile-latency-followup-samples.json) |
| 局部规划、后端供给与发布等待有何影响？ | [架构验证](compile-architecture-validation.md) · [证据包](compile-architecture-evidence.zip) |
| 冷热构建是否产生相同 IR？ | [确定性跟踪](compiler-ir-determinism-followup.md) · [跟踪数据](compiler-ir-trace-evidence.zip) |
| 既有性能基线和 AI 实验如何复查？ | [性能基线](perf-baseline.json) · [AI 历史实验](ai/EXPERIMENTS.md) |
| AI 能找到正确的声明、发现被改写断言掩盖的回归吗？ | [M1 工具验收、分组对照与限制](ai/M1.md) |
