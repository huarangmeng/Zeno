# Zeno 仓库 AI 协作指南

Zeno 是一门面向原生程序的系统语言，编译器与宿主运行时均由 Zeno 实现。本文件提供全局架构导航、常用验证命令、语言/工程硬不变量与跨模块同步边界；进入具体目录前请优先阅读对应模块的 `AGENTS.md`。

## 1. 目录与模块导航

| 目录 | 角色 | 关键信息 | 模块指南 |
| --- | --- | --- | --- |
| `compiler/` | Zeno 编译器（包名 `zeno`） | 63 个 `.zn` 文件（~49k 行）；6 阶段流水线，直出文本 LLVM IR 并调用 `clang` | [compiler/AGENTS.md](compiler/AGENTS.md) |
| `runtime/` | Zeno 宿主运行时（包名 `runtime`） | 30 个 `.zn` 文件（~13k 行，含 `sys/` 适配层）；导出 106 个 `runtime.<mod>.<name>` 符号 | [runtime/AGENTS.md](runtime/AGENTS.md) |
| `lib/zeno/` | 内建标准库（`core` / `alloc` / `std`） | 3 个内建包、30 个 `.zn` 文件；混合纯 Zeno 实现与编译器/运行时降级声明 | [lib/zeno/AGENTS.md](lib/zeno/AGENTS.md) |
| `tests/` | 规格测试集与运行时 ABI 烟雾测试 | `tests/spec/` 72 项（9 类）+ `tests/runtime/` 4 套 C++ 烟雾测试与 106 符号门禁；包级黑盒测试在各包同级 `tests/` | [tests/AGENTS.md](tests/AGENTS.md) |
| `scripts/` | 构建、自验证与测试驱动脚本 | `dev_verify.sh`（日常快验）、`verify_bootstrap.sh`（双不动点门禁）、`run_spec_tests.py`（87 项规格+包级测试+示例看板） | [scripts/AGENTS.md](scripts/AGENTS.md) |
| `examples/` | 可执行语言示例 | 10 个 `.zn` 示例；`run_spec_tests.py` 自动验收（`hello.zn` 额外校验 Dev/Release 二进制） | [examples/AGENTS.md](examples/AGENTS.md) |
| `docs/` | 语言规范、冻结设计与工程文档 | 18 篇文档，设计决策与冻结规则的唯一权威来源 | [docs/AGENTS.md](docs/AGENTS.md) |
| `archive/stage0/` | 封存的冷启动种子 | **日常开发勿改**；仅在无本地种子时由 `--from-stage0` 冷启动 | [archive/stage0/AGENTS.md](archive/stage0/AGENTS.md) |

## 2. 常用构建与验证命令

环境要求：`clang` / `clang++`（macOS 优先 `/opt/homebrew/opt/llvm@22/bin/clang`，可通过 `ZENO_LLVM_CLANG` 指定）与 Python 3（仅用标准库）；**不需要 CMake**。

```sh
# 1. 日常快速自验证（L1：单趟构建 out/dev/zeno + 新编译器反向 check + 46/46 编译器自测）
scripts/dev_verify.sh
scripts/dev_verify.sh --check-only                                  # L0：仅种子 check compiler
scripts/dev_verify.sh --test lib/zeno/alloc --filter vec            # 单趟构建并定向跑包测试
scripts/dev_verify.sh --spec --category compile-fail --filter from  # 单趟构建并跑指定分类 spec

# 2. 完整双不动点自举复验（L2：优先复用 ~/.zeno/bootstrap/zeno 或 out/bootstrap/zeno，产出无后缀成品）
scripts/verify_bootstrap.sh [--skip-spec] [--install-seed]

# 3. 无本地种子时的冷启动（L3：从 archive/stage0/ 构建冷启动种子再跑完整双不动点）
scripts/verify_bootstrap.sh --from-stage0 --install-seed

# 4. 单独运行运行时 ABI 106 符号校验 + 4/4 烟雾测试
tests/runtime/run_smoke.sh out/bootstrap/libzeno-runtime.a

# 5. 运行全量或按条件过滤的规格、包级测试与示例测试（87/87）
python3 scripts/run_spec_tests.py --compiler out/bootstrap/zeno
python3 scripts/run_spec_tests.py --compiler out/bootstrap/zeno --category compile-fail --filter from
python3 scripts/run_spec_tests.py --compiler out/bootstrap/zeno --category package-tests

# 6. 直接使用编译器子命令（自动探测同目录 libzeno-runtime.a；包目录支持白盒 src/ + 黑盒 tests/**/*.zn）
out/bootstrap/zeno check path/to/file.zn --diagnostic-format json
out/bootstrap/zeno test path/to/pkg_or_file [--filter <pattern>]
out/bootstrap/zeno build compiler --release -o out/dev/zeno
```

常用环境变量：
- `ZENO_LLVM_CLANG`：覆盖编译器和自举脚本调用的 `clang` 路径（未设时 `verify_bootstrap.sh` 自动探测 `llvm@22`）。
- `ZENO_RUNTIME_LIB`：显式覆盖链接阶段使用的纯 Zeno 运行时静态库路径（未设时自动探测同目录及 `out/bootstrap/libzeno-runtime.a`）。
- `ZENO_SEED` / `ZENO_SEED_RUNTIME`：`verify_bootstrap.sh` 的默认种子编译器与运行时库路径。
- `ZENO_CACHE_DIR`：增量缓存目录覆盖（`run_spec_tests.py` 默认自动使用临时目录）。

## 3. 核心架构与跨模块同步边界

### 3.1 编译流水线
```text
源码 (.zn) / 清单 (Zeno.toml, Zeno.lock)
  └─ lex.zn ──▶ parse/ (AST Arena) ──▶ resolve/ (包图/模块拓扑/符号表/可见性)
      ──▶ sema/ (类型/借用NLL/来源from/效果不动点/契约事实/单态化/HIR)
      ──▶ lowerMir/ (CFG/Drop作用域/MIR/example测试入口)
      ──▶ llvm/ (确定性文本 .ll + 内建 shim + runtime.<mod>.<name> 声明)
      ──▶ clang (-x ir) + libzeno-runtime.a ──▶ 原生二进制 / .o
```

### 3.2 四方 ABI 同步铁律
修改任何标准库容器布局、宿主能力签名或底层运行时符号时，**必须同步核对以下 4 处**，否则会破坏链接、布局或双不动点：
1. **标准库声明**：`lib/zeno/{core,alloc,std}/src/*.zn`（公共 API 签名与效果/契约）。
2. **编译器降级与布局常量**：
   - `compiler/src/llvm/state.zn`（`stringBufferLlvm`、`vectorLlvm`、`hashMapLlvm`、`boxLlvm`、`commandStateLlvm` 等硬编码结构体 LLVM 类型）；
   - `compiler/src/llvm/shims{Collections,Host,Raw,Helpers}.zn` 与 `compiler/src/llvm/runtimeAbi.zn`（shim 生成与外部符号声明）。
3. **纯 Zeno 运行时实现**：`runtime/src/*.zn` 与 `runtime/src/sys/*.zn`（`@Layout(C)` 结构体字段顺序、`@Export("runtime.<mod>.<name>")` 精确符号名；OS 差异只能通过 `@Os(...)` 在 `sys/` 适配层编译期选择）。
4. **运行时 ABI 门禁**：`tests/runtime/include/*.h`（通过 `ZENO_RUNTIME_ASM("runtime.*")` 绑定符号）与 `tests/runtime/run_smoke.sh`（106 符号白名单与 4 套烟雾测试）。

## 4. 编写与修改 Zeno 代码的硬约束（避坑清单）

1. **文件即模块，强制小驼峰**：包名、目录、`.zn` 文件名必须为合法小驼峰（`[a-z][A-Za-z0-9]*`），禁止下划线与首字母大写，禁止仅大小写不同的重名模块（`compiler/src/resolve/loader.zn` 严格校验）。
2. **显式导入与可见性**：默认文件私有，`pkg` 同包可见，`pub` 外部可见。禁止通配符导入（无 `use foo.*`）。
3. **所有权与视图**：`let` 深不可变，`var` 可变；写入形参标 `mut`；转移具名非 `Copy` 拥有者必须显式写 `move`（消费接收者写 `(move x).f()`）；返回视图在签名中写 `-> [mut] T from x`；视图类型不能放入普通可逸出结构体字段。
4. **文档注释位置**：`//!` 只能写在文件顶部（`use` 与声明之前）；`///` 必须写在 `@Annotation` **之前**，不能夹在注解与声明之间（见 `tests/spec/compile-pass/docComments.zn` 与 `compiler/src/parse.zn` 示例）。
5. **整数溢出与数值转换**：普通 `+`/`-`/`*` 默认做溢出检查（`@NoPanic` 下需事实证明不溢出）；底层指针/位运算需显式使用回绕运算符 `+%`、`-%`、`*%`（参见 `runtime/src/*.zn`）。
6. **字符串插值与大括号**：Zeno 字符串字面量支持 `{expr}` 插值，因此字面量中的字面 `{` / `}` 必须双写为 `{{` / `}}`（尤其在 `compiler/src/llvm/*.zn` 拼接 LLVM IR 时特别容易漏写）。
7. **确定性与不动点**：编译器产出的 `.ll`、JSON 诊断（按 `(package, file, startByte, code)` 排序）与 `Zeno.api` 必须 100% 确定性；禁止依赖哈希遍历顺序或系统时间/路径差异，否则 `compiler2.ll == compiler3.ll` 或 `runtime1.ll == runtime2.ll` 门禁会失败。
8. **延后特性显式诊断**：`async/await` 状态机降级（`E9001`）、远程 Git/Registry 依赖（`E9002`）、`panic = unwind`（`E9003`）为延后实现项，必须显式报对应诊断码，且 `compile-fail` 用例禁止用 staged 诊断蒙混通过。
9. **修改设计冻结项的同步要求**：按 [docs/DESIGN_AUDIT.md](docs/DESIGN_AUDIT.md)，修改任何语言规则必须同步更新规范文档、对应 `examples/`、`tests/spec/` 正反用例，且切勿在日常任务中改动 `archive/stage0/`（除非改动了 `compiler/` 自身依赖的语法导致冷启动断裂）。
10. **构建产物隔离**：所有临时构建产物只写入 `out/` 或 `build/`（均在 `.gitignore` 中），不要在源码目录遗留 `.ll` / `.o` / `.zeno-cache` 文件。
