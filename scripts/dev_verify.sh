#!/usr/bin/env bash
# Zeno 日常快速自验证脚本（单趟构建 + 编译器自查/自测 + 定向测试，不触发完整自举重建）。
#
# 默认（不带 --test / --spec）执行 L2 编译器自验证闭环：
#   1. 本地种子单趟构建独立 CLI（packages/cli，含编译器内核）-> out/dev/zeno
#   2. 新 out/dev/zeno 反向 check compiler（自查自身源码）
#   3. 新 out/dev/zeno test compiler（执行编译器全部内置单元测试）
#   4. test_build_pipeline.py 验证真实增量、缓存与公开摘要回归
#
# 分层约定见 docs/reference/TESTING.md：
#   - --check-only 对应 L0；
#   - --test/--spec/--filter 是按改动面收敛的 L1/L2；
#   - --with-runtime 按依赖顺序先重建运行时归档，再构建链接新运行时的 CLI，
#     最后用新 CLI 重新生成并校验运行时，避免旧归档造成假通过。
#
# 用法：
#   scripts/dev_verify.sh [选项]
#
# 示例：
#   scripts/dev_verify.sh                                   # L2：单趟构建 + 反向 check + 编译器自测 + 流水线回归
#   scripts/dev_verify.sh --check-only                      # L0：仅用种子快速 check compiler
#   scripts/dev_verify.sh --self-build                      # L2：额外让 out/dev/zeno 发射自身 LLVM IR 验 codegen
#   scripts/dev_verify.sh --test packages/cli               # L1/L2：构建并定向运行 CLI 包测试
#   scripts/dev_verify.sh --test packages/bench --filter coldStart  # 按过滤条件定向跑基准库测试
#   scripts/dev_verify.sh --spec --category compile-pass    # 构建并跑指定分类 spec
#   scripts/dev_verify.sh --with-runtime                    # 先重建运行时归档，再构建 CLI 并用新 CLI 重验运行时

set -euo pipefail

export PATH="/opt/homebrew/bin:/usr/local/bin:$PATH"

# The unoptimized seed can exhaust Darwin's default main-thread stack.
if [[ "$(uname -s)" == Darwin ]]; then
    ulimit -S -s hard
fi

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
# shellcheck source=scripts/seed_store.sh
source "$SCRIPT_DIR/seed_store.sh"

SEED_BIN="${ZENO_SEED:-}"
SEED_RUNTIME_DIR="${ZENO_SEED_RUNTIME_DIR:-}"
COMPILER_ARG="compiler"
RUNTIME_ARG="lib/zeno/runtime"
OUT_BIN="out/dev/zeno"
OUT_RT="out/dev/libzeno-runtime.a"
RELEASE_MODE=0
CHECK_ONLY=0
WITH_RUNTIME=0
SELF_CHECK=0
SELF_TEST=0
SELF_BUILD=0
NO_SELF=0
RUN_SPEC=0
RUN_PIPELINE=0
TEST_FILTER=""
SPEC_NO_EXAMPLES=0
CHANGED_MODE=0
DRY_RUN=0
WITH_BENCH=0
RUNTIME_SMOKES="all"
RUNTIME_BENCHES="none"
CROSS_OS_MODE="all"
TEST_TARGETS=()
CHECK_BENCH_TARGETS=()
BENCH_TARGETS=()
BENCH_FILTER=""
SPEC_CATEGORIES=()
SPEC_PACKAGES=()
SPEC_FILTERS=()
detect_default_jobs() {
    local n=1
    if command -v nproc >/dev/null 2>&1; then
        n="$(nproc 2>/dev/null || echo 1)"
    elif command -v sysctl >/dev/null 2>&1; then
        n="$(sysctl -n hw.ncpu 2>/dev/null || echo 1)"
    fi
    if ! [[ "$n" =~ ^[1-9][0-9]*$ ]]; then
        n=1
    fi
    if [[ "$n" -gt 8 ]]; then
        n=8
    fi
    printf '%s\n' "$n"
}
SPEC_JOBS="${ZENO_SPEC_JOBS:-$(detect_default_jobs)}"
PYTHON_BIN="${PYTHON:-python3}"

if [[ -n "${ZENO_LLVM_CLANG:-}" ]]; then
    CLANG_BIN="$ZENO_LLVM_CLANG"
elif [[ -x /opt/homebrew/opt/llvm@23/bin/clang ]]; then
    CLANG_BIN="/opt/homebrew/opt/llvm@23/bin/clang"
elif [[ -x /opt/homebrew/opt/llvm/bin/clang ]]; then
    CLANG_BIN="/opt/homebrew/opt/llvm/bin/clang"
elif [[ -x /usr/local/opt/llvm@23/bin/clang ]]; then
    CLANG_BIN="/usr/local/opt/llvm@23/bin/clang"
elif [[ -x /usr/local/opt/llvm/bin/clang ]]; then
    CLANG_BIN="/usr/local/opt/llvm/bin/clang"
elif command -v clang-23 >/dev/null 2>&1; then
    CLANG_BIN="$(command -v clang-23)"
else
    CLANG_BIN="clang"
fi
export ZENO_LLVM_CLANG="$CLANG_BIN"

usage() {
    cat <<'EOF'
用法: scripts/dev_verify.sh [选项]

选项:
  --seed PATH          已有种子编译器（默认依次探测 ZENO_SEED、out/bootstrap/zeno、
                       ~/.zeno/bootstrap/zeno、out/release/zeno）
  --seed-runtime-dir DIR   种子链接用运行时目录（含 libzeno-runtime.{a,bc}，未指定时自动探测）
  --check-only         L0：只用种子执行 `check compiler`，不生成二进制
  --release            以 --release (-O3 + ThinLTO) 构建 out/dev/zeno（默认 -O0 更快）
  --self-check         强制执行新编译器反向 `check compiler`（无 --test/--spec 时默认开启）
  --self-test          强制执行新编译器 `test compiler`（无 --test/--spec 时默认开启）
  --self-build         让新编译器自编译发射一次 `out/dev/self.ll`，快速验证 codegen 路径
  --no-self            只构建 out/dev/zeno，不运行反向自查与编译器自测
  --with-runtime       按编译顺序重建纯 Zeno 运行时到 out/dev/libzeno-runtime.{a,bc}，再构建链接新运行时的 CLI，并用新 CLI 重验运行时与烟雾测试
  --changed            按当前 Git 改动面自动收窄验证范围（调用 scripts/classify_changes.py；默认仅检查 benchmark/ 编译不跑计时）
  --with-bench         配合 --changed 本地额外串行执行受影响的计时基准（如 std net benchmark / runtime net_bench）
  --dry-run            配合 --changed 仅打印按改动面推导出的验证计划，不执行构建或测试
  --test PATH          构建后用新编译器运行 `zeno test PATH`（可重复指定多个目标）
  --bench PATH         构建后用新编译器运行 `zeno benchmark PATH`（可重复指定多个目标）
  --filter PATTERN     透传给 `--test` 与 `--spec` 的过滤关键字
  --spec               构建后运行 scripts/run_spec_tests.py
  --category NAME      配合 --spec 指定测试分类（可重复指定）
  --packages NAMES     配合 --spec 过滤 package-tests 的包名（逗号分隔）
  --no-examples        配合 --spec 跳过 examples/
  --pipeline           构建后运行真实增量/缓存/摘要端到端回归 test_build_pipeline.py
  --no-pipeline        明确跳过端到端回归（--test/--spec 默认跳过）
  -j, --jobs N         规格与流水线并发数（默认 min(8, CPU 核数)）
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
        --seed-runtime-dir)
            [[ $# -ge 2 ]] || { echo "错误: --seed-runtime-dir 需要目录参数" >&2; exit 2; }
            SEED_RUNTIME_DIR="$2"
            shift 2
            ;;
        --seed-runtime-dir=*)
            SEED_RUNTIME_DIR="${1#*=}"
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
        --self-check)
            SELF_CHECK=1
            shift
            ;;
        --self-test)
            SELF_TEST=1
            shift
            ;;
        --self-build)
            SELF_BUILD=1
            shift
            ;;
        --no-self)
            NO_SELF=1
            shift
            ;;
        --with-runtime)
            WITH_RUNTIME=1
            shift
            ;;
        --changed)
            CHANGED_MODE=1
            shift
            ;;
        --with-bench)
            WITH_BENCH=1
            shift
            ;;
        --dry-run)
            DRY_RUN=1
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
        --bench)
            [[ $# -ge 2 ]] || { echo "错误: --bench 需要路径参数" >&2; exit 2; }
            BENCH_TARGETS+=("$2")
            shift 2
            ;;
        --bench=*)
            BENCH_TARGETS+=("${1#*=}")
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
        --pipeline)
            RUN_PIPELINE=1
            shift
            ;;
        --no-pipeline)
            RUN_PIPELINE=0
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
        --packages)
            [[ $# -ge 2 ]] || { echo "错误: --packages 需要包名列表" >&2; exit 2; }
            SPEC_PACKAGES+=("$2")
            shift 2
            ;;
        --packages=*)
            SPEC_PACKAGES+=("${1#*=}")
            shift
            ;;
        --no-examples)
            SPEC_NO_EXAMPLES=1
            shift
            ;;
        -j|--jobs)
            [[ $# -ge 2 ]] || { echo "错误: $1 需要正整数参数" >&2; exit 2; }
            SPEC_JOBS="$2"
            shift 2
            ;;
        --jobs=*)
            SPEC_JOBS="${1#*=}"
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
        "$ROOT/out/bootstrap/zeno" \
        "$HOME/.zeno/bootstrap/zeno" \
        "$ROOT/out/seed-bootstrap/zeno" \
        "$ROOT/out/release/zeno"; do
        if [[ -x "$candidate" ]]; then
            SEED_BIN="$candidate"
            break
        fi
    done
fi

if [[ -z "$SEED_BIN" ]] && fetch_release_seed "$ROOT"; then
    SEED_BIN="$ROOT/out/seed-bootstrap/zeno"
fi

if [[ -z "$SEED_BIN" || ! -x "$SEED_BIN" ]]; then
    echo "错误: 未找到可用的种子编译器（本脚本不触发完整自举重建）。" >&2
    echo "请先一次性构建并固化种子：" >&2
    echo "  scripts/verify_bootstrap.sh --install-seed" >&2
    exit 2
fi

if [[ -z "$SEED_RUNTIME_DIR" ]]; then
    SEED_DIR="$(cd "$(dirname "$SEED_BIN")" && pwd)"
    for rt_dir in \
        "$SEED_DIR" \
        "$ROOT/out/bootstrap" \
        "$HOME/.zeno/bootstrap"; do
        if [[ -f "$rt_dir/libzeno-runtime.a" ]]; then
            SEED_RUNTIME_DIR="$rt_dir"
            break
        fi
    done
elif [[ -d "$SEED_RUNTIME_DIR" ]]; then
    SEED_RUNTIME_DIR="$(cd "$SEED_RUNTIME_DIR" && pwd)"
fi

if [[ -z "$SEED_RUNTIME_DIR" || ! -f "$SEED_RUNTIME_DIR/libzeno-runtime.a" ]]; then
    echo "错误: 未找到纯 Zeno 运行时目录（缺少 libzeno-runtime.a）；请通过 --seed-runtime-dir 指定或运行 scripts/verify_bootstrap.sh --install-seed" >&2
    exit 2
fi

SKIP_CLI_BUILD=0
if [[ "$CHANGED_MODE" -eq 1 ]]; then
    echo "==> 按当前改动面计算最小验证闭包 (scripts/classify_changes.py)"
    "$PYTHON_BIN" "$SCRIPT_DIR/classify_changes.py" --working-tree --format summary
    eval "$("$PYTHON_BIN" "$SCRIPT_DIR/classify_changes.py" --working-tree --format shell)"
    if [[ "$DRY_RUN" -eq 1 ]]; then
        exit 0
    fi
    if [[ "$ZENO_CHG_RUN_CI_PLATFORMS" -eq 0 ]]; then
        echo "PASS: 当前改动仅涉及文档/独立工具脚本，无需执行编译与行为验证。"
        exit 0
    fi
    NO_SELF=1
    if [[ "$ZENO_CHG_BUILD_RUNTIME" -eq 1 ]]; then
        WITH_RUNTIME=1
        RUNTIME_SMOKES="$ZENO_CHG_RUN_RUNTIME_SMOKES"
        if [[ "$WITH_BENCH" -eq 1 ]]; then
            RUNTIME_BENCHES="$ZENO_CHG_LOCAL_RUNTIME_BENCHES"
        else
            RUNTIME_BENCHES="none"
        fi
        CROSS_OS_MODE="$ZENO_CHG_RUN_CROSS_OS_CHECK"
    fi
    if [[ "$ZENO_CHG_CHECK_BENCHMARKS" != "none" && -n "$ZENO_CHG_CHECK_BENCHMARKS" ]]; then
        IFS=',' read -r -a CHG_CHECK_BENCHES <<<"$ZENO_CHG_CHECK_BENCHMARKS"
        for bpkg in "${CHG_CHECK_BENCHES[@]}"; do
            [[ -n "$bpkg" ]] && CHECK_BENCH_TARGETS+=("$bpkg")
        done
    fi
    if [[ "$ZENO_CHG_BUILD_TOOLCHAIN" -eq 0 ]]; then
        SKIP_CLI_BUILD=1
    fi
    if [[ "$ZENO_CHG_RUN_COMPILER_TESTS" -eq 1 && "$ZENO_CHG_MODE" == "full" ]]; then
        SELF_CHECK=1
        SELF_TEST=1
    fi
    if [[ "$ZENO_CHG_RUN_PIPELINE" -eq 1 ]]; then
        RUN_PIPELINE=1
    fi
    if [[ "$ZENO_CHG_SPEC_MODE" == "full" ]]; then
        RUN_SPEC=1
    elif [[ "$ZENO_CHG_SPEC_MODE" == "filtered" ]]; then
        if [[ -n "$ZENO_CHG_LOCAL_STD_FILTER" && "$ZENO_CHG_SPEC_CATEGORIES" == "package-tests" ]]; then
            # Fast L1/L2 local loop for isolated std/net or std/task changes
            if [[ ",$ZENO_CHG_PACKAGE_TEST_TARGETS," == *",core,"* ]]; then
                TEST_TARGETS+=("lib/zeno/core")
            fi
            if [[ ",$ZENO_CHG_PACKAGE_TEST_TARGETS," == *",runtime,"* ]]; then
                TEST_TARGETS+=("lib/zeno/runtime")
            fi
            TEST_TARGETS+=("lib/zeno/std")
            if [[ -z "$TEST_FILTER" ]]; then
                TEST_FILTER="$ZENO_CHG_LOCAL_STD_FILTER"
            fi
        else
            RUN_SPEC=1
            if [[ -n "$ZENO_CHG_SPEC_CATEGORIES" ]]; then
                SPEC_CATEGORIES+=("$ZENO_CHG_SPEC_CATEGORIES")
            fi
            if [[ -n "$ZENO_CHG_PACKAGE_TEST_TARGETS" ]]; then
                SPEC_PACKAGES+=("$ZENO_CHG_PACKAGE_TEST_TARGETS")
            fi
            if [[ "$ZENO_CHG_SPEC_INCLUDE_EXAMPLES" -eq 0 ]]; then
                SPEC_NO_EXAMPLES=1
            fi
        fi
    fi
    if [[ "$WITH_BENCH" -eq 1 && "$ZENO_CHG_LOCAL_ZENO_BENCHES" != "none" && -n "$ZENO_CHG_LOCAL_ZENO_BENCHES" ]]; then
        IFS=',' read -r -a CHG_BENCHES <<<"$ZENO_CHG_LOCAL_ZENO_BENCHES"
        for bpkg in "${CHG_BENCHES[@]}"; do
            [[ -n "$bpkg" ]] && BENCH_TARGETS+=("$bpkg")
        done
        BENCH_FILTER="$ZENO_CHG_LOCAL_ZENO_BENCH_FILTER"
    fi
fi

if [[ "$NO_SELF" -eq 0 && "${#TEST_TARGETS[@]}" -eq 0 && "${#CHECK_BENCH_TARGETS[@]}" -eq 0 && "${#BENCH_TARGETS[@]}" -eq 0 && "$RUN_SPEC" -eq 0 && "$SELF_CHECK" -eq 0 && "$SELF_TEST" -eq 0 && "$SELF_BUILD" -eq 0 ]]; then
    SELF_CHECK=1
    SELF_TEST=1
    RUN_PIPELINE=1
fi

echo "Zeno 快速自验证"
echo "  seed:        $SEED_BIN"
echo "  runtime dir: $SEED_RUNTIME_DIR"
prepare_seed_sources "$SEED_BIN"

if [[ "$CHECK_ONLY" -eq 1 ]]; then
    echo "==> [L0] check $COMPILER_ARG"
    (cd "$ROOT" && "$SEED_PROD_BIN" check "$SEED_PROD_COMPILER")
    echo "PASS: check $COMPILER_ARG 通过"
    exit 0
fi

OUT_RT_OBJ="${OUT_RT%.a}.o"
OUT_RT_BC="${OUT_RT%.a}.bc"
build_runtime_artifacts() {
    local compiler="$1"
    local runtime_dir="$2"
    mkdir -p "$ROOT/$(dirname "$OUT_RT")"
    (
        cd "$ROOT"
        RUNTIME_BUILD_ARGS=("build" "$RUNTIME_ARG")
        if [[ "$RELEASE_MODE" -eq 1 ]]; then
            RUNTIME_BUILD_ARGS+=("--release")
        fi
        RUNTIME_BUILD_ARGS+=("--emit" "obj" "-o" "$OUT_RT_OBJ")
        ZENO_RUNTIME_DIR="$runtime_dir" "$compiler" "${RUNTIME_BUILD_ARGS[@]}"
        rm -f "$OUT_RT"
        ar rcs "$OUT_RT" "$OUT_RT_OBJ"
        ZENO_RUNTIME_DIR="$runtime_dir" "$compiler" build "$RUNTIME_ARG" --release --emit bc -o "$OUT_RT_BC"
    )
}

ACTIVE_RT_DIR="$SEED_RUNTIME_DIR"
if [[ "$WITH_RUNTIME" -eq 1 ]]; then
    echo "==> [L1/runtime] 先用种子重建当前源码的运行时归档 -> $OUT_RT + $OUT_RT_BC"
    build_runtime_artifacts "$SEED_PROD_BIN" "$SEED_RUNTIME_DIR"
    ACTIVE_RT_DIR="$(cd "$ROOT/$(dirname "$OUT_RT")" && pwd)"
fi

if [[ "$SKIP_CLI_BUILD" -eq 1 ]]; then
    ACTIVE_CLI_BIN="$SEED_BIN"
    echo "==> [L1] 未改动编译器/标准库源码，直接复用种子 CLI -> $ACTIVE_CLI_BIN"
else
    BUILD_TARGET="${SEED_PROD_CLI:-packages/cli}"
    BUILD_ARGS=("build" "$BUILD_TARGET" "-o" "$OUT_BIN")
    if [[ "$RELEASE_MODE" -eq 1 ]]; then
        BUILD_ARGS+=("--release")
    fi

    echo "==> [L1] 单趟构建独立 CLI ($BUILD_TARGET) -> $OUT_BIN"
    (cd "$ROOT" && ZENO_RUNTIME_DIR="$ACTIVE_RT_DIR" "$SEED_PROD_BIN" "${BUILD_ARGS[@]}")
    ACTIVE_CLI_BIN="$ROOT/$OUT_BIN"
fi

if [[ "$WITH_RUNTIME" -eq 1 ]]; then
    echo "==> [L2/runtime] 用新 CLI 重新生成运行时归档并按改动面运行烟雾/基准 (smokes=$RUNTIME_SMOKES benches=$RUNTIME_BENCHES)"
    build_runtime_artifacts "$ACTIVE_CLI_BIN" "$ACTIVE_RT_DIR"
    if [[ "$RUNTIME_SMOKES" != "none" ]]; then
        bash "$ROOT/tests/runtime/run_smoke.sh" --smoke-only --smokes "$RUNTIME_SMOKES" "$ACTIVE_RT_DIR/libzeno-runtime.a"
    fi
    if [[ "$RUNTIME_BENCHES" != "none" ]]; then
        bash "$ROOT/tests/runtime/run_smoke.sh" --bench-only --benches "$RUNTIME_BENCHES" "$ACTIVE_RT_DIR/libzeno-runtime.a"
    fi
    if [[ "$CROSS_OS_MODE" != "none" ]]; then
        echo "==> [L2/runtime] 并发跨平台语义检查 ($CROSS_OS_MODE: Darwin / Linux / Windows-gnu / Windows-msvc)"
        CROSS_LOGS="$ROOT/out/dev/.cross-logs"
        mkdir -p "$CROSS_LOGS"
        CROSS_TRIPLES=(
            aarch64-apple-darwin
            x86_64-unknown-linux-gnu
            x86_64-pc-windows-gnu
            x86_64-pc-windows-msvc
        )
        CROSS_PIDS=()
        for triple in "${CROSS_TRIPLES[@]}"; do
            (
                set -euo pipefail
                t_cache="$CROSS_LOGS/cache-$triple"
                t_daemon="$CROSS_LOGS/daemon-$triple"
                mkdir -p "$t_cache" "$t_daemon"
                if [[ "$CROSS_OS_MODE" == "all" ]]; then
                    echo "  -> check runtime ($triple)"
                    (cd "$ROOT" && ZENO_HOST_TRIPLE="$triple" ZENO_CACHE_DIR="$t_cache" ZENO_DAEMON_DIR="$t_daemon" "$ACTIVE_CLI_BIN" check "$RUNTIME_ARG")
                fi
                echo "  -> check std ($triple)"
                (cd "$ROOT" && ZENO_HOST_TRIPLE="$triple" ZENO_CACHE_DIR="$t_cache" ZENO_DAEMON_DIR="$t_daemon" "$ACTIVE_CLI_BIN" check lib/zeno/std)
                ZENO_DAEMON_DIR="$t_daemon" "$ACTIVE_CLI_BIN" daemon stop >/dev/null 2>&1 || true
            ) >"$CROSS_LOGS/$triple.log" 2>&1 &
            CROSS_PIDS+=($!)
        done
        CROSS_FAIL=0
        for idx in "${!CROSS_PIDS[@]}"; do
            triple="${CROSS_TRIPLES[$idx]}"
            rc=0
            wait "${CROSS_PIDS[$idx]}" || rc=$?
            cat "$CROSS_LOGS/$triple.log"
            if [[ "$rc" -ne 0 ]]; then
                echo "FAIL: cross-os check ($triple, exit $rc)" >&2
                CROSS_FAIL=1
            fi
        done
        rm -rf "$CROSS_LOGS"
        if [[ "$CROSS_FAIL" -ne 0 ]]; then
            exit 1
        fi
    fi
fi

DEV_LOGS="$ROOT/out/dev/.verify-logs"
mkdir -p "$DEV_LOGS"
DEV_PIDS=()
DEV_TITLES=()
DEV_LOGFILES=()

if [[ "$SELF_CHECK" -eq 1 ]]; then
    (cd "$ROOT" && "$ACTIVE_CLI_BIN" check "$COMPILER_ARG") >"$DEV_LOGS/self_check.log" 2>&1 &
    DEV_PIDS+=($!)
    DEV_TITLES+=("[自验证] 新编译器反向 check $COMPILER_ARG")
    DEV_LOGFILES+=("$DEV_LOGS/self_check.log")
fi

if [[ "$SELF_TEST" -eq 1 ]]; then
    SELF_TEST_ARGS=("test" "$COMPILER_ARG" "--jobs" "$SPEC_JOBS")
    if [[ -n "$TEST_FILTER" ]]; then
        SELF_TEST_ARGS+=("--filter" "$TEST_FILTER")
    fi
    (cd "$ROOT" && ZENO_RUNTIME_DIR="$ACTIVE_RT_DIR" "$ACTIVE_CLI_BIN" "${SELF_TEST_ARGS[@]}") >"$DEV_LOGS/self_test.log" 2>&1 &
    DEV_PIDS+=($!)
    DEV_TITLES+=("[自验证] 运行编译器内置单元测试 (zeno test $COMPILER_ARG)")
    DEV_LOGFILES+=("$DEV_LOGS/self_test.log")
fi

if [[ "$SELF_BUILD" -eq 1 ]]; then
    SELF_LL="out/dev/self.ll"
    (cd "$ROOT" && ZENO_RUNTIME_DIR="$ACTIVE_RT_DIR" "$ACTIVE_CLI_BIN" build "$COMPILER_ARG" --emit llvm-ir -o "$SELF_LL") >"$DEV_LOGS/self_build.log" 2>&1 &
    DEV_PIDS+=($!)
    DEV_TITLES+=("[自验证] 新编译器自编译发射 LLVM IR -> $SELF_LL")
    DEV_LOGFILES+=("$DEV_LOGS/self_build.log")
fi

if [[ "$RUN_PIPELINE" -eq 1 ]]; then
    (cd "$ROOT" && ZENO_LLVM_CLANG="$CLANG_BIN" ZENO_RUNTIME_DIR="$ACTIVE_RT_DIR" \
        "$PYTHON_BIN" "$ROOT/scripts/test_build_pipeline.py" --compiler "$ACTIVE_CLI_BIN" --jobs "$SPEC_JOBS") >"$DEV_LOGS/pipeline.log" 2>&1 &
    DEV_PIDS+=($!)
    DEV_TITLES+=("[自验证] 真实增量、构建复用与公开摘要端到端回归 (jobs=$SPEC_JOBS)")
    DEV_LOGFILES+=("$DEV_LOGS/pipeline.log")
fi

DEV_FAIL=0
for idx in "${!DEV_PIDS[@]}"; do
    rc=0
    wait "${DEV_PIDS[$idx]}" || rc=$?
    echo "==> ${DEV_TITLES[$idx]}"
    cat "${DEV_LOGFILES[$idx]}"
    if [[ "$rc" -ne 0 ]]; then
        echo "FAIL: ${DEV_TITLES[$idx]} (exit $rc)" >&2
        DEV_FAIL=1
    fi
done
rm -rf "$DEV_LOGS"
if [[ "$DEV_FAIL" -ne 0 ]]; then
    exit 1
fi

if [[ "${#TEST_TARGETS[@]}" -gt 0 ]]; then
    for target in "${TEST_TARGETS[@]}"; do
        echo "==> zeno test $target"
        TEST_ARGS=("test" "$target" "--jobs" "$SPEC_JOBS")
        if [[ -n "$TEST_FILTER" ]]; then
            TEST_ARGS+=("--filter" "$TEST_FILTER")
        fi
        (cd "$ROOT" && ZENO_RUNTIME_DIR="$ACTIVE_RT_DIR" "$ACTIVE_CLI_BIN" "${TEST_ARGS[@]}")
    done
fi

if [[ "$RUN_SPEC" -eq 1 ]]; then
    SPEC_ARGS=("$ROOT/scripts/run_spec_tests.py" "--compiler" "$ACTIVE_CLI_BIN" "--jobs" "$SPEC_JOBS")
    for cat_name in "${SPEC_CATEGORIES[@]}"; do
        SPEC_ARGS+=("--category" "$cat_name")
    done
    for pkg_name in "${SPEC_PACKAGES[@]}"; do
        SPEC_ARGS+=("--packages" "$pkg_name")
    done
    for flt in "${SPEC_FILTERS[@]}"; do
        SPEC_ARGS+=("--filter" "$flt")
    done
    if [[ "$SPEC_NO_EXAMPLES" -eq 1 ]]; then
        SPEC_ARGS+=("--no-examples")
    fi
    echo "==> 运行规格测试"
    (cd "$ROOT" && ZENO_RUNTIME_DIR="$ACTIVE_RT_DIR" "$PYTHON_BIN" "${SPEC_ARGS[@]}")
fi

if [[ "${#CHECK_BENCH_TARGETS[@]}" -gt 0 ]]; then
    for bpkg in "${CHECK_BENCH_TARGETS[@]}"; do
        echo "==> zeno check $bpkg --benchmark"
        (cd "$ROOT" && ZENO_RUNTIME_DIR="$ACTIVE_RT_DIR" "$ACTIVE_CLI_BIN" check "$bpkg" --benchmark)
    done
fi

if [[ "${#BENCH_TARGETS[@]}" -gt 0 ]]; then
    echo "==> 本地串行运行受影响的基准套件: ${BENCH_TARGETS[*]}"
    BENCH_RUNNER_ARGS=(--samples 5 --warmup-ns 5000000 --target-ns 5000000)
    if [[ -n "$BENCH_FILTER" ]]; then
        BENCH_RUNNER_ARGS+=(--filter "$BENCH_FILTER")
    fi
    (
        cd "$ROOT"
        ZENO_RUNTIME_DIR="$ACTIVE_RT_DIR" "$ACTIVE_CLI_BIN" benchmark "${BENCH_TARGETS[@]}" \
            --release --jobs "$SPEC_JOBS" -- "${BENCH_RUNNER_ARGS[@]}"
    )
elif [[ "$CHANGED_MODE" -eq 1 && "$ZENO_CHG_LOCAL_ZENO_BENCHES" != "none" && -n "$ZENO_CHG_LOCAL_ZENO_BENCHES" ]]; then
    echo "提示: 本次改动命中基准套件 ($ZENO_CHG_LOCAL_ZENO_BENCHES)，本地可按需加 --with-bench 或手动运行:"
    if [[ -n "$ZENO_CHG_LOCAL_ZENO_BENCH_FILTER" ]]; then
        echo "  $ACTIVE_CLI_BIN benchmark $ZENO_CHG_LOCAL_ZENO_BENCHES --release -- --filter $ZENO_CHG_LOCAL_ZENO_BENCH_FILTER"
    else
        echo "  $ACTIVE_CLI_BIN benchmark $ZENO_CHG_LOCAL_ZENO_BENCHES --release"
    fi
fi

echo "PASS: 快速自验证完成 ($ACTIVE_CLI_BIN)"
