#!/usr/bin/env bash
# Zeno 零 C++ 日常快速验证脚本（单趟 Dev/Release 构建 + 定向测试，永不触发 C++ stage0 冷启动）。
#
# 用法：
#   scripts/dev_verify.sh [选项]
#
# 示例：
#   scripts/dev_verify.sh --check-only                      # 仅用种子快速 check compiler
#   scripts/dev_verify.sh --test lib/zeno/alloc             # 编译 out/dev/zeno 并测试标准库包
#   scripts/dev_verify.sh --test path/to/pkg --filter foo   # 按过滤条件定向跑包测试
#   scripts/dev_verify.sh --spec --category compile-pass    # 编译 out/dev/zeno 并跑指定分类 spec
#   scripts/dev_verify.sh --with-runtime                    # 顺带重编纯 Zeno 运行时并跑 4/4 烟雾测试

set -euo pipefail

export PATH="/opt/homebrew/bin:/usr/local/bin:$PATH"

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"

SEED_BIN="${ZENO_SEED:-}"
SEED_RUNTIME="${ZENO_SEED_RUNTIME:-}"
COMPILER_ARG="compiler"
RUNTIME_ARG="runtime"
OUT_BIN="out/dev/zeno"
OUT_RT="out/dev/libzeno-runtime.a"
RELEASE_MODE=0
CHECK_ONLY=0
WITH_RUNTIME=0
RUN_SPEC=0
TEST_FILTER=""
SPEC_NO_EXAMPLES=0
TEST_TARGETS=()
SPEC_CATEGORIES=()
SPEC_FILTERS=()
PYTHON_BIN="${PYTHON:-python3}"

if [[ -n "${ZENO_LLVM_CLANG:-}" ]]; then
    CLANG_BIN="$ZENO_LLVM_CLANG"
elif [[ -x /opt/homebrew/opt/llvm@22/bin/clang ]]; then
    CLANG_BIN="/opt/homebrew/opt/llvm@22/bin/clang"
elif [[ -x /usr/local/opt/llvm@22/bin/clang ]]; then
    CLANG_BIN="/usr/local/opt/llvm@22/bin/clang"
elif command -v clang-22 >/dev/null 2>&1; then
    CLANG_BIN="$(command -v clang-22)"
else
    CLANG_BIN="clang"
fi
export ZENO_LLVM_CLANG="$CLANG_BIN"

usage() {
    cat <<'EOF'
用法: scripts/dev_verify.sh [选项]

选项:
  --seed PATH          已有零 C++ 种子编译器（默认依次探测 ZENO_SEED、out/bootstrap/zeno2、
                       ~/.zeno/bootstrap/zeno、out/release/zeno）
  --seed-runtime PATH  种子链接用纯 Zeno 运行时静态库（未指定时自动探测）
  --check-only         只用种子执行 `check compiler`，不生成二进制
  --release            以 --release (-O2) 构建 out/dev/zeno（默认 -O0 更快）
  --with-runtime       同步重编纯 Zeno 运行时到 out/dev/libzeno-runtime.a 并跑 4/4 烟雾测试
  --test PATH          构建后用新编译器运行 `zeno test PATH`（可重复指定多个目标）
  --filter PATTERN     透传给 `--test` 与 `--spec` 的过滤关键字
  --spec               构建后运行 scripts/run_spec_tests.py
  --category NAME      配合 --spec 指定测试分类（可重复指定）
  --no-examples        配合 --spec 跳过 examples/
  -o, --out PATH       输出编译器二进制路径（默认 out/dev/zeno）
  -h, --help           显示本帮助

提示: 若本地尚无零 C++ 种子，请先一次性执行:
  scripts/verify_bootstrap.sh --install-seed
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --seed)
            [[ $# -ge 2 ]] || { echo "错误: --seed 需要路径参数" >&2; exit 2; }
            SEED_BIN="$2"
            shift 2
            ;;
        --seed=*)
            SEED_BIN="${1#*=}"
            shift
            ;;
        --seed-runtime)
            [[ $# -ge 2 ]] || { echo "错误: --seed-runtime 需要路径参数" >&2; exit 2; }
            SEED_RUNTIME="$2"
            shift 2
            ;;
        --seed-runtime=*)
            SEED_RUNTIME="${1#*=}"
            shift
            ;;
        --check-only)
            CHECK_ONLY=1
            shift
            ;;
        --release)
            RELEASE_MODE=1
            shift
            ;;
        --with-runtime)
            WITH_RUNTIME=1
            shift
            ;;
        --test)
            [[ $# -ge 2 ]] || { echo "错误: --test 需要路径参数" >&2; exit 2; }
            TEST_TARGETS+=("$2")
            shift 2
            ;;
        --test=*)
            TEST_TARGETS+=("${1#*=}")
            shift
            ;;
        --filter)
            [[ $# -ge 2 ]] || { echo "错误: --filter 需要关键字参数" >&2; exit 2; }
            TEST_FILTER="$2"
            SPEC_FILTERS+=("$2")
            shift 2
            ;;
        --filter=*)
            TEST_FILTER="${1#*=}"
            SPEC_FILTERS+=("${1#*=}")
            shift
            ;;
        --spec)
            RUN_SPEC=1
            shift
            ;;
        --category)
            [[ $# -ge 2 ]] || { echo "错误: --category 需要分类名" >&2; exit 2; }
            SPEC_CATEGORIES+=("$2")
            shift 2
            ;;
        --category=*)
            SPEC_CATEGORIES+=("${1#*=}")
            shift
            ;;
        --no-examples)
            SPEC_NO_EXAMPLES=1
            shift
            ;;
        -o|--out)
            [[ $# -ge 2 ]] || { echo "错误: $1 需要输出路径" >&2; exit 2; }
            OUT_BIN="$2"
            shift 2
            ;;
        --out=*)
            OUT_BIN="${1#*=}"
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "错误: 未知参数: $1" >&2
            usage >&2
            exit 2
            ;;
    esac
done

if [[ -z "$SEED_BIN" ]]; then
    for candidate in \
        "$ROOT/out/bootstrap/zeno2" \
        "$HOME/.zeno/bootstrap/zeno" \
        "$ROOT/out/release/zeno"; do
        if [[ -x "$candidate" ]]; then
            SEED_BIN="$candidate"
            break
        fi
    done
fi

if [[ -z "$SEED_BIN" || ! -x "$SEED_BIN" ]]; then
    echo "错误: 未找到可用的零 C++ 种子编译器（本脚本不触发 C++ stage0 冷启动）。" >&2
    echo "请先一次性构建并固化种子：" >&2
    echo "  scripts/verify_bootstrap.sh --install-seed" >&2
    exit 2
fi

if [[ -z "$SEED_RUNTIME" ]]; then
    SEED_DIR="$(cd "$(dirname "$SEED_BIN")" && pwd)"
    for rt_candidate in \
        "$SEED_DIR/libzeno-runtime2.a" \
        "$SEED_DIR/libzeno-runtime.a" \
        "$SEED_DIR/libzeno-runtime1.a" \
        "$ROOT/out/bootstrap/libzeno-runtime2.a" \
        "$HOME/.zeno/bootstrap/libzeno-runtime.a"; do
        if [[ -f "$rt_candidate" ]]; then
            SEED_RUNTIME="$rt_candidate"
            break
        fi
    done
fi

if [[ -z "$SEED_RUNTIME" || ! -f "$SEED_RUNTIME" ]]; then
    echo "错误: 未找到纯 Zeno 运行时静态库；请通过 --seed-runtime 指定或运行 scripts/verify_bootstrap.sh --install-seed" >&2
    exit 2
fi

echo "Zeno 零 C++ 快速验证"
echo "  seed:    $SEED_BIN"
echo "  runtime: $SEED_RUNTIME"

if [[ "$CHECK_ONLY" -eq 1 ]]; then
    echo "==> check $COMPILER_ARG"
    (cd "$ROOT" && "$SEED_BIN" check "$COMPILER_ARG")
    echo "PASS: check $COMPILER_ARG 通过"
    exit 0
fi

BUILD_ARGS=("build" "$COMPILER_ARG" "-o" "$OUT_BIN")
if [[ "$RELEASE_MODE" -eq 1 ]]; then
    BUILD_ARGS+=("--release")
fi

echo "==> 单趟构建 $COMPILER_ARG -> $OUT_BIN"
(cd "$ROOT" && ZENO_RUNTIME_LIB="$SEED_RUNTIME" "$SEED_BIN" "${BUILD_ARGS[@]}")

ACTIVE_RT="$SEED_RUNTIME"
if [[ "$WITH_RUNTIME" -eq 1 ]]; then
    mkdir -p "$ROOT/$(dirname "$OUT_RT")"
    OUT_RT_OBJ="${OUT_RT%.a}.o"
    echo "==> 重编纯 Zeno 运行时 $RUNTIME_ARG -> $OUT_RT"
    (
        cd "$ROOT"
        "$ROOT/$OUT_BIN" build "$RUNTIME_ARG" --release --emit obj -o "$OUT_RT_OBJ"
        rm -f "$OUT_RT"
        ar rcs "$OUT_RT" "$OUT_RT_OBJ"
    )
    ACTIVE_RT="$ROOT/$OUT_RT"
    bash "$ROOT/tests/runtime/run_smoke.sh" "$ACTIVE_RT"
fi

if [[ "${#TEST_TARGETS[@]}" -gt 0 ]]; then
    for target in "${TEST_TARGETS[@]}"; do
        echo "==> zeno test $target"
        TEST_ARGS=("test" "$target")
        if [[ -n "$TEST_FILTER" ]]; then
            TEST_ARGS+=("--filter" "$TEST_FILTER")
        fi
        (cd "$ROOT" && ZENO_RUNTIME_LIB="$ACTIVE_RT" "$ROOT/$OUT_BIN" "${TEST_ARGS[@]}")
    done
fi

if [[ "$RUN_SPEC" -eq 1 ]]; then
    SPEC_ARGS=("$ROOT/scripts/run_spec_tests.py" "--compiler" "$ROOT/$OUT_BIN")
    for cat_name in "${SPEC_CATEGORIES[@]}"; do
        SPEC_ARGS+=("--category" "$cat_name")
    done
    for flt in "${SPEC_FILTERS[@]}"; do
        SPEC_ARGS+=("--filter" "$flt")
    done
    if [[ "$SPEC_NO_EXAMPLES" -eq 1 ]]; then
        SPEC_ARGS+=("--no-examples")
    fi
    echo "==> 运行规格测试"
    (cd "$ROOT" && ZENO_RUNTIME_LIB="$ACTIVE_RT" "$PYTHON_BIN" "${SPEC_ARGS[@]}")
fi

echo "PASS: 零 C++ 快速验证完成 ($OUT_BIN)"
