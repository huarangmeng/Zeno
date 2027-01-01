# 形式化验证总体设计

Zeno 按**性质**给出验证结论。阅读一个库接口时，先看它对哪些合法输入承诺什么，再看当前实现兑现了哪些承诺，最后看传递信任账本披露了哪些不可消除的底层假设。

## 怎样读一份验证结果

[标准库的二分查找](../lib/zeno/core/src/slice.zn)声明了如下返回契约（节选）：

```zeno
pub fun binarySearch(self, target: T) -> Option<USize>
    ensures result is Some(index) ==> index < self.len()
```

在仓库根目录可单独查看此方法的完整验证结果：

```sh
zeno verify lib/zeno/core --filter core.slice.Slice.binarySearch --tier 2 --json
```

报告分别列出 `obligations`（每条义务的目标、路径、规则、是否经 `verifyKernel` 独立核验）、`coverage`（基于 `PolyMir` 的独立站点覆盖比对）、`trustDeps` / `unresolvedDeps`（传递信任与上游兑现状态）以及 `summary` 汇总计数。过滤运行只反映匹配函数子集，不会覆盖全包 `.zcs` 摘要。

## 编译与验证的双路径架构

- **`zeno check` / `zeno build` / `zeno test`**：仅运行 `compiler/engine` 内置的确定性规则与安全检查消除，不读取 `<pkg>/proofs/`，也不依赖外部 SMT 求解器。
- **`zeno verify`**：默认经纯 Zeno `zeno daemon` 热路径复用工作区快照与上游摘要，统一执行：
  1. 内置确定性求解与 MIR CFG 单公式 WP 补证；
  2. 独立零 `trust` 内核 `compiler/verifyKernel`（`< 3,000` 行）对 ZPF1 证明证书（命题/EUF/精确 `BigInt` Farkas/整数切割/数组/位向量）的逐步重放核验；
  3. 有界反例搜索（BMC）、受监管 `WarmSmtWorkerPool`（Z3 / cvc5，配 Z3 与 Alethe 独立证明检查）；
  4. `PolyMir` 覆盖审计、跨包 `.zcs` 传递信任闭合、MIR 锁守卫跨 `await` 与锁序环检测、ZMM 权限审计、`Secret<T>` 常时间非干涉、Tier 2 实时 LLVM IR 翻译验证与 RFC 8032 Ed25519 `.zpkg` 验证段签名。
- **IDE 交互**：`zeno lsp` 直接在热 `LspRootSnapshot` 上响应 `zeno/proofState`，提供毫秒级单函数/光标处证明状态与修复建议，不写磁盘缓存。

详细语法、证明语义与 TCB 边界见[形式化验证规范](reference/FORMAL_VERIFICATION.md)，包边界与内部模块设计见[形式化验证架构](reference/FORMAL_VERIFICATION_ARCHITECTURE.md)，命令行参数见 [CLI 契约](reference/CLI_CONTRACT.md#210-zeno-verify)。
