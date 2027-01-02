#!/usr/bin/env bash
# Zeno 零 C++ 双不动点自举验证门禁（M5 完全自举）。
#
# 默认链路（中间各代产物收拢在 out/bootstrap/stages/）：
#   seed (纯 Zeno 预置种子)
#     -> stages/zeno1
#     -> stages/runtime1.ll + stages/rt1/{libzeno-runtime.a,libzeno-runtime.bc}
#     -> stages/compiler2.ll + stages/zeno2              (零 C++ 编译器)
#     -> stages/runtime2.ll + stages/rt2/{libzeno-runtime.a,libzeno-runtime.bc}
#     -> stages/compiler3.ll + stages/zeno3              (零 C++ 编译器复编)
#     -> stages/cli2                                     (独立 CLI，用引擎 + rt2 构建)
#   门禁断言：
#     1. runtime1.ll == runtime2.ll   (运行时字节级不动点)
#     2. compiler2.ll == compiler3.ll (编译器字节级不动点)
#     3. zeno2 / zeno3 零 libc++ / libstdc++ 依赖
#     4. tests/runtime/run_smoke.sh 4/4 运行时测试通过（148/148 runtime.<mod>.<name> 符号）
#     5. zeno test compiler 编译器自身全部单元测试通过
#     6. 独立 CLI 通过全量 tests/spec + package-tests + examples，且 zeno2/zeno3 的 JSON 诊断字节一致
#   最终发布无后缀产物：
#     out/bootstrap/zeno                              (独立 CLI，兼作下一代种子)
#     out/bootstrap/libzeno-runtime.a
#     out/bootstrap/libzeno-runtime.bc
#
# 默认使用 -O0 单模块不动点；传 --release 时走方案 C：
#   - 多单元并行 ThinLTO (-O3 -flto=thin + 链接期 ThinLTO 缓存 + 可重现链接)
#   - 跨代跨并发流式多单元 IR 清单不动点（覆盖全部上游包与根包 CGU，零巨型单模块 LTO）
#   - 可选 --verify-binary / --compare-spec 额外复编 gen3/zeno 并校验最终可执行文件字节一致
# 用法：
#   scripts/verify_bootstrap.sh [--seed PATH] [--seed-runtime-dir DIR]
#                               [--compiler DIR] [--runtime DIR] [--out DIR] [--skip-spec]
#                               [--release] [--single-generation] [--verify-binary]
#                               [--compare-spec] [--install-seed]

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
INSTALL_SEED=0
RELEASE_MODE=0
PGO_MODE=0
SINGLE_GEN=0
COMPARE_SPEC=0
VERIFY_BINARY=0
COMPILER_ARG="apps/zeno-core"
COMPILER_LIB_ARG="compiler/engine"
RUNTIME_ARG="lib/zeno/runtime"
OUT_ARG="out/bootstrap"
SKIP_SPEC=0
SPEC_TIMEOUT=120
RUNTIME_SMOKES="all"
RUNTIME_BENCHES="none"
ZENO_BENCHES="none"
CHECK_BENCHMARKS="none"
SKIP_FFI=0
SKIP_COMPILER_TEST=0
SKIP_PIPELINE=0
CROSS_OS_MODE="all"
SPEC_CATEGORIES_CSV=""
SPEC_PACKAGES_CSV=""
SPEC_NO_EXAMPLES=0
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
用法: scripts/verify_bootstrap.sh [选项]

选项:
  --seed PATH              已有纯 Zeno 种子编译器路径（兼容 ZENO_SEED 环境变量）
  --seed-runtime-dir DIR   种子编译器链接用运行时目录（含 libzeno-runtime.{a,bc}，未指定时自动探测）
  --compiler DIR       Zeno 编译器源码包目录（默认 compiler）
  --runtime DIR        Zeno 运行时源码包目录（默认 runtime）
  --out DIR            自举产物与测试报告输出目录（默认 out/bootstrap）
  --spec-timeout SEC   规格验收中每条命令的超时秒数（正整数，默认 120）
  --jobs N             规格与回归并发数（默认 min(8, CPU 核数)，亦可用 ZENO_SPEC_JOBS 覆盖）
  --skip-spec          只执行双不动点、零 C++ 校验、运行时测试与编译器自测，跳过 tests/spec 回归
  --compare-spec       在双不动点基础上额外用 zeno3 再跑一遍全量 tests/spec 并做跨代 JSON 字节差分
  --verify-binary      在 --release 模式下额外链接 gen3/zeno 并校验 gen2/zeno == gen3/zeno 二进制字节一致
  --single-generation  单代验证：只用种子编译当前源码一代并运行全部门禁，跳过双不动点复编（用于 CI 快速验证）
  --release            走方案 C 多单元并行 ThinLTO (-O3 + 链接期缓存 + 可重现链接) 与跨代跨并发 IR 清单不动点
  --install-seed       验收通过后将无后缀 zeno、libzeno-runtime.a 与 libzeno-runtime.bc 安装到 ~/.zeno/bootstrap/
  --runtime-smokes S   运行时功能烟雾过滤（all|none|csv，默认 all）
  --runtime-benches S  运行时基准门禁过滤（all|none|csv，默认 none，仅本地按需开启）
  --zeno-benches S     要串行运行的 Zeno benchmark 包列表（none|csv，默认 none，仅本地按需开启）
  --check-benchmarks S 要执行 `zeno benchmark check <pkg>` 的包列表（none|csv，默认 none）
  --skip-ffi           跳过 C FFI 烟雾测试
  --skip-compiler-test 跳过编译器内置单元测试
  --skip-pipeline      跳过 test_build_pipeline.py 回归
  --cross-os MODE      跨平台语义检查范围（all|std|none，默认 all）
  --spec-categories S  透传给 run_spec_tests.py 的 --category 逗号列表
  --spec-packages S    透传给 run_spec_tests.py 的 --packages 逗号列表
  --spec-no-examples   透传给 run_spec_tests.py 的 --no-examples
  -h, --help           显示本帮助

退出码: 0 通过；1 构建/不动点/测试失败；2 参数或前置条件缺失。
EOF
}

resolve_exec_path() {
    local candidate="$1"
    if [[ "$candidate" == */* ]]; then
        if [[ -x "$candidate" ]]; then
            local dir base
            dir="$(cd "$(dirname "$candidate")" && pwd)"
            base="$(basename "$candidate")"
            printf '%s/%s\n' "$dir" "$base"
            return 0
        fi
        if [[ -x "$ROOT/$candidate" ]]; then
            printf '%s/%s\n' "$ROOT" "$candidate"
            return 0
        fi
        return 1
    fi
    if command -v "$candidate" >/dev/null 2>&1; then
        command -v "$candidate"
        return 0
    fi
    return 1
}

sha256_file() {
    "$PYTHON_BIN" - "$1" <<'PY'
import hashlib
import sys

with open(sys.argv[1], "rb") as handle:
    print(hashlib.sha256(handle.read()).hexdigest())
PY
}

check_zero_cpp_linkage() {
    local binary="$1"
    local label="$2"
    local libs=""
    if command -v otool >/dev/null 2>&1; then
        libs="$(otool -L "$binary")"
    elif command -v ldd >/dev/null 2>&1; then
        libs="$(ldd "$binary")"
    else
        echo "警告: 未找到 otool/ldd，跳过 $label 动态库依赖校验"
        return 0
    fi
    echo "==> 检查 $label 零 C++ 依赖:"
    printf '%s\n' "$libs"
    if grep -Eq 'libc\+\+|libstdc\+\+' <<<"$libs"; then
        echo "FAIL: $label 仍链接了 C++ 运行时库！" >&2
        exit 1
    fi
    echo "PASS: $label 零 C++ 运行时依赖"
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --seed)
            [[ $# -ge 2 ]] || { echo "错误: $1 需要路径参数" >&2; exit 2; }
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
        --compiler|--stage1)
            [[ $# -ge 2 ]] || { echo "错误: $1 需要目录参数" >&2; exit 2; }
            COMPILER_ARG="$2"
            shift 2
            ;;
        --compiler=*|--stage1=*)
            COMPILER_ARG="${1#*=}"
            shift
            ;;
        --runtime)
            [[ $# -ge 2 ]] || { echo "错误: --runtime 需要目录参数" >&2; exit 2; }
            RUNTIME_ARG="$2"
            shift 2
            ;;
        --runtime=*)
            RUNTIME_ARG="${1#*=}"
            shift
            ;;
        --out)
            [[ $# -ge 2 ]] || { echo "错误: --out 需要目录参数" >&2; exit 2; }
            OUT_ARG="$2"
            shift 2
            ;;
        --out=*)
            OUT_ARG="${1#*=}"
            shift
            ;;
        --spec-timeout)
            [[ $# -ge 2 ]] || { echo "错误: $1 需要秒数参数" >&2; exit 2; }
            SPEC_TIMEOUT="$2"
            shift 2
            ;;
        --spec-timeout=*)
            SPEC_TIMEOUT="${1#*=}"
            shift
            ;;
        --jobs|-j)
            [[ $# -ge 2 ]] || { echo "错误: $1 需要正整数参数" >&2; exit 2; }
            SPEC_JOBS="$2"
            shift 2
            ;;
        --jobs=*)
            SPEC_JOBS="${1#*=}"
            shift
            ;;
        --skip-spec)
            SKIP_SPEC=1
            shift
            ;;
        --compare-spec)
            COMPARE_SPEC=1
            shift
            ;;
        --verify-binary)
            VERIFY_BINARY=1
            shift
            ;;
        --release)
            RELEASE_MODE=1
            shift
            ;;
        --pgo)
            PGO_MODE=1
            RELEASE_MODE=1
            shift
            ;;
        --single-generation)
            SINGLE_GEN=1
            shift
            ;;
        --install-seed)
            INSTALL_SEED=1
            shift
            ;;
        --runtime-smokes)
            [[ $# -ge 2 ]] || { echo "错误: --runtime-smokes 需要参数" >&2; exit 2; }
            RUNTIME_SMOKES="$2"
            shift 2
            ;;
        --runtime-smokes=*)
            RUNTIME_SMOKES="${1#*=}"
            shift
            ;;
        --runtime-benches)
            [[ $# -ge 2 ]] || { echo "错误: --runtime-benches 需要参数" >&2; exit 2; }
            RUNTIME_BENCHES="$2"
            shift 2
            ;;
        --runtime-benches=*)
            RUNTIME_BENCHES="${1#*=}"
            shift
            ;;
        --zeno-benches)
            [[ $# -ge 2 ]] || { echo "错误: --zeno-benches 需要参数" >&2; exit 2; }
            ZENO_BENCHES="$2"
            shift 2
            ;;
        --zeno-benches=*)
            ZENO_BENCHES="${1#*=}"
            shift
            ;;
        --check-benchmarks)
            [[ $# -ge 2 ]] || { echo "错误: --check-benchmarks 需要参数" >&2; exit 2; }
            CHECK_BENCHMARKS="$2"
            shift 2
            ;;
        --check-benchmarks=*)
            CHECK_BENCHMARKS="${1#*=}"
            shift
            ;;
        --skip-ffi)
            SKIP_FFI=1
            shift
            ;;
        --skip-compiler-test)
            SKIP_COMPILER_TEST=1
            shift
            ;;
        --skip-pipeline)
            SKIP_PIPELINE=1
            shift
            ;;
        --cross-os)
            [[ $# -ge 2 ]] || { echo "错误: --cross-os 需要参数 (all|std|none)" >&2; exit 2; }
            CROSS_OS_MODE="$2"
            shift 2
            ;;
        --cross-os=*)
            CROSS_OS_MODE="${1#*=}"
            shift
            ;;
        --spec-categories)
            [[ $# -ge 2 ]] || { echo "错误: --spec-categories 需要参数" >&2; exit 2; }
            SPEC_CATEGORIES_CSV="$2"
            shift 2
            ;;
        --spec-categories=*)
            SPEC_CATEGORIES_CSV="${1#*=}"
            shift
            ;;
        --spec-packages)
            [[ $# -ge 2 ]] || { echo "错误: --spec-packages 需要参数" >&2; exit 2; }
            SPEC_PACKAGES_CSV="$2"
            shift 2
            ;;
        --spec-packages=*)
            SPEC_PACKAGES_CSV="${1#*=}"
            shift
            ;;
        --spec-no-examples)
            SPEC_NO_EXAMPLES=1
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

if ! [[ "$SPEC_JOBS" =~ ^[1-9][0-9]*$ ]]; then
    echo "error: ZENO_SPEC_JOBS 必须为正整数" >&2
    exit 2
fi
if ! [[ "$SPEC_TIMEOUT" =~ ^[1-9][0-9]*$ ]]; then
    echo "错误: --spec-timeout 必须为正整数" >&2
    exit 2
fi
if [[ "$SINGLE_GEN" -eq 1 && ( "$COMPARE_SPEC" -eq 1 || "$VERIFY_BINARY" -eq 1 ) ]]; then
    echo "错误: --single-generation 不构建 zeno3，不能与 --compare-spec / --verify-binary 同时使用" >&2
    exit 2
fi

if ! command -v "$PYTHON_BIN" >/dev/null 2>&1; then
    echo "错误: 找不到 Python 解释器: $PYTHON_BIN" >&2
    exit 2
fi

if [[ "$OUT_ARG" = /* ]]; then
    OUT_PATH="$OUT_ARG"
else
    OUT_PATH="$ROOT/$OUT_ARG"
fi
STAGES_PATH="$OUT_PATH/stages"
mkdir -p "$OUT_PATH" "$STAGES_PATH"

if [[ -z "$SEED_BIN" ]]; then
    for candidate in \
        "$HOME/.zeno/bootstrap/zeno" \
        "$ROOT/out/seed-bootstrap/bin/zeno" \
        "$ROOT/out/bootstrap/zeno" \
        "$ROOT/out/release/zeno"; do
        if [[ -x "$candidate" ]]; then
            SEED_BIN="$candidate"
            break
        fi
    done
fi

if [[ -z "$SEED_BIN" ]] && fetch_release_seed "$ROOT"; then
    SEED_BIN="$ROOT/out/seed-bootstrap/bin/zeno"
fi

if [[ -z "$SEED_BIN" ]]; then
    echo "错误: 未找到可用的纯 Zeno 种子编译器。" >&2
    echo "请通过 --seed PATH 或 ZENO_SEED 指定已有种子，或将种子安装到 ~/.zeno/bootstrap/。" >&2
    exit 2
fi

SEED_ABS="$(resolve_exec_path "$SEED_BIN" || true)"
if [[ -z "$SEED_ABS" || ! -x "$SEED_ABS" ]]; then
    echo "错误: 种子编译器不可执行: $SEED_BIN" >&2
    exit 2
fi

if [[ -z "$SEED_RUNTIME_DIR" ]]; then
    SEED_DIR="$(dirname "$SEED_ABS")"
    for rt_dir in "$SEED_DIR" "$SEED_DIR/../lib" "$SEED_DIR"/../targets/*/runtime; do
        if [[ -f "$rt_dir/libzeno-runtime.a" ]]; then
            SEED_RUNTIME_DIR="$(cd "$rt_dir" && pwd)"
            break
        fi
    done
elif [[ -d "$SEED_RUNTIME_DIR" ]]; then
    SEED_RUNTIME_DIR="$(cd "$SEED_RUNTIME_DIR" && pwd)"
fi

ZENO1_BIN="$STAGES_PATH/zeno1"
if [[ "$RELEASE_MODE" -eq 1 ]]; then
    mkdir -p "$STAGES_PATH/gen2" "$STAGES_PATH/gen3"
    ZENO2_BIN="$STAGES_PATH/gen2/zeno"
    ZENO3_BIN="$STAGES_PATH/gen3/zeno"
else
    ZENO2_BIN="$STAGES_PATH/zeno2"
    ZENO3_BIN="$STAGES_PATH/zeno3"
fi
COMP2_MANIFEST="$STAGES_PATH/compiler2.ir-manifest.txt"
COMP3_MANIFEST="$STAGES_PATH/compiler3.ir-manifest.txt"
STAGE1_CACHE="$STAGES_PATH/cache1"
STAGE2_CACHE="$STAGES_PATH/cache2"
STAGE3_CACHE="$STAGES_PATH/cache3"
RT0_LL="$STAGES_PATH/runtime0.ll"
RT0_OBJ="$STAGES_PATH/runtime0.o"
RT0_DIR="$STAGES_PATH/rt0"
RT0_LIB="$RT0_DIR/libzeno-runtime.a"
RT0_BC="$RT0_DIR/libzeno-runtime.bc"
COMP1_LL="$STAGES_PATH/compiler1.ll"
RT1_LL="$STAGES_PATH/runtime1.ll"
RT2_LL="$STAGES_PATH/runtime2.ll"
RT1_OBJ="$STAGES_PATH/runtime1.o"
RT2_OBJ="$STAGES_PATH/runtime2.o"
RT1_DIR="$STAGES_PATH/rt1"
RT2_DIR="$STAGES_PATH/rt2"
RT1_LIB="$RT1_DIR/libzeno-runtime.a"
RT2_LIB="$RT2_DIR/libzeno-runtime.a"
RT1_BC="$RT1_DIR/libzeno-runtime.bc"
RT2_BC="$RT2_DIR/libzeno-runtime.bc"
mkdir -p "$RT0_DIR" "$RT1_DIR" "$RT2_DIR"
COMP2_LL="$STAGES_PATH/compiler2.ll"
COMP3_LL="$STAGES_PATH/compiler3.ll"
CLI2_BIN="$STAGES_PATH/cli2"
CLI2_CACHE="$STAGES_PATH/cli-cache2"
CLI2_CACHE_PERSIST=0
if [[ "$SINGLE_GEN" -eq 1 && -n "${ZENO_CI_CACHE_DIR:-}" ]]; then
    CLI2_CACHE="$ZENO_CI_CACHE_DIR/cli2"
    CLI2_CACHE_PERSIST=1
fi
CLI3_BIN="$STAGES_PATH/cli3"
CLI3_CACHE="$STAGES_PATH/cli-cache3"
FINAL_BIN="$OUT_PATH/zeno"
FINAL_RT="$OUT_PATH/libzeno-runtime.a"
FINAL_RT_BC="$OUT_PATH/libzeno-runtime.bc"

MODE_ARGS=()
MODE_LABEL="debug (-O0)"
CLANG_OPT="-O0"
if [[ "$RELEASE_MODE" -eq 1 ]]; then
    MODE_ARGS=(--release)
    MODE_LABEL="release (-O3 + ThinLTO)"
    CLANG_OPT="-O3"
fi
if [[ "$SINGLE_GEN" -eq 1 ]]; then
    MODE_LABEL="$MODE_LABEL, single-generation"
fi

LINK_LIBS=(-pthread)
LTO_LINK_ARGS=()
if [[ "$(uname -s)" == Linux ]]; then
    LINK_LIBS+=(-ldl -lm)
    LTO_LINK_ARGS=(-fuse-ld=lld "-Wl,--thinlto-jobs=$SPEC_JOBS" "-Wl,--threads=$SPEC_JOBS")
elif [[ "$(uname -s)" == Darwin ]]; then
    if command -v ld64.lld >/dev/null 2>&1; then
        LTO_LINK_ARGS=(-fuse-ld=lld "-Wl,--thinlto-jobs=$SPEC_JOBS" "-Wl,--threads=$SPEC_JOBS")
    elif [[ -x /opt/homebrew/opt/lld/bin/ld64.lld ]]; then
        LTO_LINK_ARGS=(-fuse-ld=/opt/homebrew/opt/lld/bin/ld64.lld "-Wl,--thinlto-jobs=$SPEC_JOBS" "-Wl,--threads=$SPEC_JOBS")
    elif [[ -x /usr/local/opt/lld/bin/ld64.lld ]]; then
        LTO_LINK_ARGS=(-fuse-ld=/usr/local/opt/lld/bin/ld64.lld "-Wl,--thinlto-jobs=$SPEC_JOBS" "-Wl,--threads=$SPEC_JOBS")
    fi
fi

compile_ir_to_archive() {
    local ir_path="$1"
    local obj_path="$2"
    local lib_path="$3"
    local bc_path="$4"
    "$CLANG_BIN" -Wno-override-module -x ir "$ir_path" -c "$CLANG_OPT" -o "$obj_path"
    rm -f "$lib_path"
    ar rcs "$lib_path" "$obj_path"
    "$CLANG_BIN" -Wno-override-module -x ir "$ir_path" -c -O3 -flto=thin -o "$bc_path"
}

compile_ir_to_bin() {
    local ir_path="$1"
    local rt_lib="$2"
    local rt_bc="$3"
    local out_bin="$4"
    if [[ "$RELEASE_MODE" -eq 1 ]]; then
        "$CLANG_BIN" -Wno-override-module -x ir "$ir_path" -x none -O3 -flto=thin \
            ${LTO_LINK_ARGS[@]+"${LTO_LINK_ARGS[@]}"} -o "$out_bin" "$rt_bc" "${LINK_LIBS[@]}"
    else
        "$CLANG_BIN" -Wno-override-module -x ir "$ir_path" -x none "$CLANG_OPT" -o "$out_bin" "$rt_lib" "${LINK_LIBS[@]}"
    fi
}

echo "Zeno 零 C++ 双不动点自举验证"
echo "  repo:         $ROOT"
echo "  seed:         $SEED_ABS"
echo "  seed runtime: ${SEED_RUNTIME_DIR:-<auto>}"
echo "  compiler:     $COMPILER_ARG"
echo "  runtime:      $RUNTIME_ARG"
echo "  out:          $OUT_PATH"
echo "  mode:         $MODE_LABEL"
echo "  jobs:         $SPEC_JOBS"

BOOT_T0="$SECONDS"
prepare_seed_sources "$SEED_ABS"

# If the seed binary lives inside an installed SDK (with toolchain.toml),
# copy it into a standalone path for Stage 1 so it compiles against the
# current repository's lib/zeno/ stdlib and honors ZENO_RUNTIME_DIR rather
# than pinning to the older SDK's preinstalled packages/runtime.
SEED_STAGE1_BIN="$SEED_PROD_BIN"
SEED_REAL="$("$PYTHON_BIN" -c 'import os, sys; print(os.path.realpath(sys.argv[1]))' "$SEED_PROD_BIN")"
SEED_SDK_CAND="$(dirname "$(dirname "$SEED_REAL")")"
if [[ -f "$SEED_SDK_CAND/toolchain.toml" ]]; then
    SEED_STAGE1_BIN="$STAGES_PATH/seed-standalone"
    cp "$SEED_REAL" "$SEED_STAGE1_BIN"
    chmod +x "$SEED_STAGE1_BIN"
fi

build_zeno1_with_rt0() {
    (
        cd "$ROOT"
        "$SEED_STAGE1_BIN" build "$SEED_PROD_RUNTIME" ${MODE_ARGS[@]+"${MODE_ARGS[@]}"} --jobs 1 --emit llvm-ir -o "$RT0_LL"
        compile_ir_to_archive "$RT0_LL" "$RT0_OBJ" "$RT0_LIB" "$RT0_BC"
        if [[ "$RELEASE_MODE" -eq 1 ]]; then
            ZENO_RUNTIME_DIR="$RT0_DIR" \
                "$SEED_STAGE1_BIN" build "$SEED_PROD_COMPILER" --release --cache-dir "$STAGE1_CACHE" -o "$ZENO1_BIN"
        else
            "$SEED_STAGE1_BIN" build "$SEED_PROD_COMPILER" ${MODE_ARGS[@]+"${MODE_ARGS[@]}"} --jobs 1 --emit llvm-ir -o "$COMP1_LL"
            compile_ir_to_bin "$COMP1_LL" "$RT0_LIB" "$RT0_BC" "$ZENO1_BIN"
        fi
    )
}

# 1. seed -> zeno1 (优先走原生多单元并发编译与缓存；若种子运行时缺少新符号或未含 .bc，
#    自动先用 seed 编译当前运行时到 rt0 再链接 zeno1)
echo "==> [1/6] seed 编译 $COMPILER_ARG -> zeno1"
rm -rf "$STAGE1_CACHE" "$STAGE2_CACHE" "$STAGE3_CACHE"
if ! (
    cd "$ROOT"
    if [[ -n "$SEED_RUNTIME_DIR" ]]; then
        ZENO_RUNTIME_DIR="$SEED_RUNTIME_DIR" \
            "$SEED_STAGE1_BIN" build "$SEED_PROD_COMPILER" ${MODE_ARGS[@]+"${MODE_ARGS[@]}"} \
            --cache-dir "$STAGE1_CACHE" -o "$ZENO1_BIN"
    else
        "$SEED_STAGE1_BIN" build "$SEED_PROD_COMPILER" ${MODE_ARGS[@]+"${MODE_ARGS[@]}"} \
            --cache-dir "$STAGE1_CACHE" -o "$ZENO1_BIN"
    fi
); then
    echo "==> [1/6] 种子直接链接未通过，改用 seed 先编译当前运行时再链接 zeno1"
    build_zeno1_with_rt0
fi
BOOT_T1="$SECONDS"

# 2. zeno1 -> runtime1.ll -> rt1/{libzeno-runtime.a,libzeno-runtime.bc}
# zeno1 由外部旧种子构建并链接旧 seed-runtime，这里固定 --jobs 1 避免旧运行时/旧代码生成影响第一代自举，
# 同时与第 4/5 步 zeno2 并行模式做跨并发字节级不动点比对。
echo "==> [2/6] zeno1 编译纯 Zeno 运行时 $RUNTIME_ARG -> runtime1.ll + rt1/libzeno-runtime.{a,bc}"
(
    cd "$ROOT"
    "$ZENO1_BIN" build "$RUNTIME_ARG" ${MODE_ARGS[@]+"${MODE_ARGS[@]}"} --jobs 1 --emit llvm-ir -o "$RT1_LL"
    compile_ir_to_archive "$RT1_LL" "$RT1_OBJ" "$RT1_LIB" "$RT1_BC"
)
BOOT_T2="$SECONDS"

STAGE3_JOBS="$SPEC_JOBS"
if [[ "$STAGE3_JOBS" -lt 2 ]]; then
    STAGE3_JOBS=2
elif [[ "$STAGE3_JOBS" -gt 16 ]]; then
    STAGE3_JOBS=16
fi
STAGE5_JOBS=2
if [[ "$STAGE3_JOBS" -eq 2 ]]; then
    STAGE5_JOBS=4
fi
BUILT_ZENO3=0

if [[ "$SINGLE_GEN" -eq 1 ]]; then
    echo "==> [3-5/6] 单代验证：跳过双不动点复编，直接以 zeno1 + rt1 作为验证与发布产物"
    ZENO2_BIN="$ZENO1_BIN"
    RT2_LL="$RT1_LL"
    RT2_DIR="$RT1_DIR"
    RT2_LIB="$RT1_LIB"
    RT2_BC="$RT1_BC"
    BUILT_ZENO3=0
    BOOT_T3="$SECONDS"
    BOOT_T4="$SECONDS"
    BOOT_T5="$SECONDS"
else
# 3. zeno1 + rt1 -> 零 C++ zeno2 (+ IR 不动点基线)
if [[ "$RELEASE_MODE" -eq 1 ]]; then
    echo "==> [3/6] zeno1 多单元并行 ThinLTO 编译 $COMPILER_ARG -> gen2/zeno + compiler2.ir-manifest.txt (jobs=$STAGE3_JOBS)"
    (
        cd "$ROOT"
        ZENO_RUNTIME_DIR="$RT1_DIR" "$ZENO1_BIN" build "$COMPILER_ARG" --release \
            --jobs "$STAGE3_JOBS" \
            --cache-dir "$STAGE2_CACHE" \
            --ir-manifest "$COMP2_MANIFEST" \
            -o "$ZENO2_BIN"
    )
    ln -sf "gen2/zeno" "$STAGES_PATH/zeno2"
else
    echo "==> [3/6] zeno1 链接纯 Zeno 运行时编译 $COMPILER_ARG -> compiler2.ll + zeno2"
    (
        cd "$ROOT"
        ZENO_RUNTIME_DIR="$RT1_DIR" "$ZENO1_BIN" build "$COMPILER_ARG" --jobs 1 --emit llvm-ir -o "$COMP2_LL"
        compile_ir_to_bin "$COMP2_LL" "$RT1_LIB" "$RT1_BC" "$ZENO2_BIN"
    )
fi
BOOT_T3="$SECONDS"

# 4. zeno2 -> runtime2.ll -> 立即校验运行时不动点 -> rt2/{libzeno-runtime.a,libzeno-runtime.bc}
echo "==> [4/6] zeno2 复编纯 Zeno 运行时 $RUNTIME_ARG -> runtime2.ll + rt2/libzeno-runtime.{a,bc}"
(
    cd "$ROOT"
    "$ZENO2_BIN" build "$RUNTIME_ARG" ${MODE_ARGS[@]+"${MODE_ARGS[@]}"} --emit llvm-ir -o "$RT2_LL"
    compile_ir_to_archive "$RT2_LL" "$RT2_OBJ" "$RT2_LIB" "$RT2_BC"
)
RT1_SHA="$(sha256_file "$RT1_LL")"
RT2_SHA="$(sha256_file "$RT2_LL")"
if cmp -s "$RT1_LL" "$RT2_LL"; then
    echo "PASS: 运行时不动点达成 (runtime1.ll == runtime2.ll, sha256=$RT1_SHA)"
else
    echo "FAIL: 运行时不动点失败 (runtime1.ll != runtime2.ll)" >&2
    echo "  runtime1.ll: $RT1_SHA" >&2
    echo "  runtime2.ll: $RT2_SHA" >&2
    exit 1
fi
BOOT_T4="$SECONDS"

# 5. zeno2 + rt2 -> 编译器跨代跨并发不动点校验 (+ 可选 zeno3)
if [[ "$RELEASE_MODE" -eq 1 ]]; then
    if [[ "$COMPARE_SPEC" -eq 1 || "$VERIFY_BINARY" -eq 1 ]]; then
        echo "==> [5/6] zeno2 多单元并行 ThinLTO 复编 $COMPILER_ARG -> gen3/zeno + compiler3.ir-manifest.txt (jobs=$STAGE5_JOBS)"
        (
            cd "$ROOT"
            ZENO_RUNTIME_DIR="$RT2_DIR" "$ZENO2_BIN" build "$COMPILER_ARG" --release \
                --jobs "$STAGE5_JOBS" \
                --cache-dir "$STAGE3_CACHE" \
                --ir-manifest "$COMP3_MANIFEST" \
                -o "$ZENO3_BIN"
        )
        ln -sf "gen3/zeno" "$STAGES_PATH/zeno3"
        BUILT_ZENO3=1
    else
        echo "==> [5/6] zeno2 流式发射多单元 IR 清单验证跨代跨并发不动点 -> compiler3.ir-manifest.txt (jobs=$STAGE5_JOBS)"
        (
            cd "$ROOT"
            ZENO_RUNTIME_DIR="$RT2_DIR" "$ZENO2_BIN" build "$COMPILER_ARG" --release \
                --jobs "$STAGE5_JOBS" \
                --emit ir-manifest \
                --cache-dir "$STAGE3_CACHE" \
                -o "$COMP3_MANIFEST"
        )
    fi
    COMP2_SHA="$(sha256_file "$COMP2_MANIFEST")"
    COMP3_SHA="$(sha256_file "$COMP3_MANIFEST")"
    if cmp -s "$COMP2_MANIFEST" "$COMP3_MANIFEST"; then
        echo "PASS: 多单元编译器不动点达成 (compiler2.ir-manifest == compiler3.ir-manifest, jobs $STAGE3_JOBS vs $STAGE5_JOBS, sha256=$COMP2_SHA)"
    else
        echo "FAIL: 多单元编译器不动点失败 (compiler2.ir-manifest != compiler3.ir-manifest)" >&2
        diff -u "$COMP2_MANIFEST" "$COMP3_MANIFEST" >&2 || true
        exit 1
    fi
    if [[ "$BUILT_ZENO3" -eq 1 ]]; then
        BIN2_SHA="$(sha256_file "$ZENO2_BIN")"
        BIN3_SHA="$(sha256_file "$ZENO3_BIN")"
        if cmp -s "$ZENO2_BIN" "$ZENO3_BIN"; then
            echo "PASS: 可重现二进制不动点达成 (gen2/zeno == gen3/zeno, sha256=$BIN2_SHA)"
        else
            echo "FAIL: 可重现二进制不动点失败 (gen2/zeno != gen3/zeno)" >&2
            echo "  gen2/zeno: $BIN2_SHA" >&2
            echo "  gen3/zeno: $BIN3_SHA" >&2
            exit 1
        fi
    fi
else
    echo "==> [5/6] zeno2 链接纯 Zeno 运行时复编 $COMPILER_ARG -> compiler3.ll + zeno3"
    (
        cd "$ROOT"
        ZENO_RUNTIME_DIR="$RT2_DIR" "$ZENO2_BIN" build "$COMPILER_ARG" --emit llvm-ir -o "$COMP3_LL"
        compile_ir_to_bin "$COMP3_LL" "$RT2_LIB" "$RT2_BC" "$ZENO3_BIN"
    )
    BUILT_ZENO3=1
    COMP2_SHA="$(sha256_file "$COMP2_LL")"
    COMP3_SHA="$(sha256_file "$COMP3_LL")"
    if cmp -s "$COMP2_LL" "$COMP3_LL"; then
        echo "PASS: 编译器不动点达成 (compiler2.ll == compiler3.ll, sha256=$COMP2_SHA)"
    else
        echo "FAIL: 编译器不动点失败 (compiler2.ll != compiler3.ll)" >&2
        echo "  compiler2.ll: $COMP2_SHA" >&2
        echo "  compiler3.ll: $COMP3_SHA" >&2
        exit 1
    fi
fi
BOOT_T5="$SECONDS"
fi

build_standalone_cli() {
    local engine="$1"
    local runtime_dir="$2"
    local output="$3"
    local cache="$4"
    local keep_cache="${5:-0}"
    if [[ "$keep_cache" -ne 1 ]]; then
        rm -rf "$cache"
    fi
    mkdir -p "$cache" "$(dirname "$output")"
    (
        cd "$ROOT"
        ZENO_DEBUG_STATIC=1 ZENO_RUNTIME_DIR="$runtime_dir" "$engine" build apps/cli \
            ${MODE_ARGS[@]+"${MODE_ARGS[@]}"} \
            --jobs "$SPEC_JOBS" \
            --cache-dir "$cache" -o "$output"
    )
}

LOGS_DIR="$STAGES_PATH/logs"
mkdir -p "$LOGS_DIR"

# Overlap runtime symbol + functional smoke verification with standalone CLI build;
# latency-sensitive runtime/Zeno benchmarks run serially in the quiet window right after Stage 6.
PID_RT=""
if [[ "$RUNTIME_SMOKES" != "none" ]]; then
    (bash "$ROOT/tests/runtime/run_smoke.sh" --smoke-only --smokes "$RUNTIME_SMOKES" "$RT2_LIB") >"$LOGS_DIR/runtime_smoke.log" 2>&1 &
    PID_RT=$!
fi

echo "==> 构建独立 Zeno CLI (apps/cli) -> $CLI2_BIN (jobs=$SPEC_JOBS)"
if [[ "$PGO_MODE" -eq 1 ]]; then
    LLVM_PROFDATA_BIN="$(dirname "$CLANG_BIN")/llvm-profdata"
    if [[ ! -x "$LLVM_PROFDATA_BIN" ]]; then
        LLVM_PROFDATA_BIN="$(command -v llvm-profdata 2>/dev/null || true)"
    fi
    if [[ -z "$LLVM_PROFDATA_BIN" || ! -x "$LLVM_PROFDATA_BIN" ]]; then
        echo "FAIL: --pgo 需要 llvm-profdata，但未找到" >&2
        exit 1
    fi
    PGO_DIR="$STAGES_PATH/pgo"
    PGO_GEN_BIN="$PGO_DIR/cli-pgo-gen"
    PGO_RAW_DIR="$PGO_DIR/raw"
    PGO_PROF="$PGO_DIR/zeno.profdata"
    rm -rf "$PGO_DIR"
    mkdir -p "$PGO_RAW_DIR"
    echo "==> [PGO 1/3] 构建带插桩的 Release CLI -> $PGO_GEN_BIN"
    if ! (cd "$ROOT" && ZENO_PGO_GENERATE="$PGO_RAW_DIR" ZENO_DEBUG_STATIC=1 \
        ZENO_RUNTIME_DIR="$RT2_DIR" "$ZENO2_BIN" build apps/cli --release \
        --jobs "$SPEC_JOBS" --cache-dir "$PGO_DIR/cache-gen" -o "$PGO_GEN_BIN"); then
        if [[ -n "$PID_RT" ]]; then wait "$PID_RT" || true; fi
        echo "FAIL: PGO 插桩 CLI 构建失败" >&2
        exit 1
    fi
    echo "==> [PGO 2/3] 用编译器自检与自编采集热路径 Profile"
    (cd "$ROOT" && ZENO_RUNTIME_DIR="$RT2_DIR" ZENO_DEBUG_BACKEND=clang \
        "$PGO_GEN_BIN" build "$COMPILER_ARG" --cache-dir "$PGO_DIR/cache-train-debug" -o "$PGO_DIR/train-out") >/dev/null
    (cd "$ROOT" && ZENO_RUNTIME_DIR="$RT2_DIR" ZENO_DEBUG_BACKEND=clang \
        "$PGO_GEN_BIN" test "$COMPILER_LIB_ARG" --cache-dir "$PGO_DIR/cache-train-test") >/dev/null
    "$LLVM_PROFDATA_BIN" merge -o "$PGO_PROF" "$PGO_RAW_DIR"/*.profraw
    echo "==> [PGO 3/3] 使用 Profile 构建 PGO+ThinLTO 优化 CLI -> $CLI2_BIN"
    if ! (cd "$ROOT" && ZENO_PGO_USE="$PGO_PROF" ZENO_DEBUG_STATIC=1 \
        ZENO_RUNTIME_DIR="$RT2_DIR" "$ZENO2_BIN" build apps/cli --release \
        --jobs "$SPEC_JOBS" --cache-dir "$CLI2_CACHE" -o "$CLI2_BIN"); then
        if [[ -n "$PID_RT" ]]; then wait "$PID_RT" || true; fi
        echo "FAIL: PGO 优化 CLI 构建失败" >&2
        exit 1
    fi
else
    if ! build_standalone_cli "$ZENO2_BIN" "$RT2_DIR" "$CLI2_BIN" "$CLI2_CACHE" "$CLI2_CACHE_PERSIST"; then
        if [[ -n "$PID_RT" ]]; then wait "$PID_RT" || true; fi
        echo "FAIL: 独立 Zeno CLI 构建失败" >&2
        exit 1
    fi
fi

# 6. 零 C++ 链接 + 并行运行选定的运行时/FFI/编译器单测/端到端流水线门禁
echo "==> [6/6] 零 C++ 依赖与按改动面选定的门禁 (smokes=$RUNTIME_SMOKES benches=$RUNTIME_BENCHES zeno_benches=$ZENO_BENCHES cross_os=$CROSS_OS_MODE)"
check_zero_cpp_linkage "$ZENO2_BIN" "zeno2"
if [[ "$BUILT_ZENO3" -eq 1 ]]; then
    check_zero_cpp_linkage "$ZENO3_BIN" "zeno3"
fi
check_zero_cpp_linkage "$CLI2_BIN" "cli2"

PID_FFI=""
if [[ "$SKIP_FFI" -eq 0 ]]; then
    (ZENO_LLVM_CLANG="$CLANG_BIN" bash "$ROOT/tests/ffi/run_smoke.sh" "$CLI2_BIN" "$RT2_LIB") >"$LOGS_DIR/ffi_smoke.log" 2>&1 &
    PID_FFI=$!
fi
PID_CTEST=""
if [[ "$SKIP_COMPILER_TEST" -eq 0 ]]; then
    (
        cd "$ROOT"
        if [[ "$SINGLE_GEN" -eq 1 && -n "${ZENO_CI_CACHE_DIR:-}" ]]; then
            mkdir -p "$ZENO_CI_CACHE_DIR/compiler-test"
            ZENO_RUNTIME_DIR="$RT2_DIR" ZENO_CACHE_DIR="$ZENO_CI_CACHE_DIR/compiler-test" "$CLI2_BIN" test "$COMPILER_LIB_ARG" --jobs "$SPEC_JOBS"
        else
            ZENO_RUNTIME_DIR="$RT2_DIR" "$CLI2_BIN" test "$COMPILER_LIB_ARG" --jobs "$SPEC_JOBS"
        fi
    ) >"$LOGS_DIR/compiler_test.log" 2>&1 &
    PID_CTEST=$!
fi
PID_CHECK_BENCH=""
if [[ "$CHECK_BENCHMARKS" != "none" && -n "$CHECK_BENCHMARKS" ]]; then
    (
        set -euo pipefail
        cd "$ROOT"
        b_cache="$STAGES_PATH/bench-check-cache"
        b_daemon="$STAGES_PATH/bench-check-daemon"
        mkdir -p "$b_cache" "$b_daemon"
        IFS=',' read -r -a CHECK_BENCH_PKGS <<<"$CHECK_BENCHMARKS"
        echo "==> 检查受影响包的 benchmark/ 编译语义 (${CHECK_BENCH_PKGS[*]})"
        for bpkg in "${CHECK_BENCH_PKGS[@]}"; do
            [[ -n "$bpkg" ]] || continue
            echo "  -> zeno benchmark check $bpkg"
            ZENO_RUNTIME_DIR="$RT2_DIR" ZENO_CACHE_DIR="$b_cache" ZENO_DAEMON_DIR="$b_daemon" "$CLI2_BIN" benchmark check "$bpkg"
        done
        ZENO_DAEMON_DIR="$b_daemon" "$CLI2_BIN" daemon stop >/dev/null 2>&1 || true
        rm -rf "$b_cache" "$b_daemon"
    ) >"$LOGS_DIR/check_benchmarks.log" 2>&1 &
    PID_CHECK_BENCH=$!
fi
PID_PIPE=""
if [[ "$SKIP_PIPELINE" -eq 0 ]]; then
    (cd "$ROOT" && ZENO_LLVM_CLANG="$CLANG_BIN" ZENO_RUNTIME_DIR="$RT2_DIR" \
        "$PYTHON_BIN" "$SCRIPT_DIR/test_build_pipeline.py" --compiler "$CLI2_BIN" --jobs "$SPEC_JOBS") >"$LOGS_DIR/pipeline.log" 2>&1 &
    PID_PIPE=$!
fi
PID_FV=""
if [[ "$SKIP_COMPILER_TEST" -eq 0 || "$SKIP_PIPELINE" -eq 0 ]]; then
    (
        set -euo pipefail
        cd "$ROOT"
        fv_cache="$STAGES_PATH/fv-cache"
        fv_daemon="$STAGES_PATH/fv-daemon"
        mkdir -p "$fv_cache" "$fv_daemon"
        ZENO_LLVM_CLANG="$CLANG_BIN" ZENO_RUNTIME_DIR="$RT2_DIR" \
            ZENO_CACHE_DIR="$fv_cache" ZENO_DAEMON_DIR="$fv_daemon" ZENO_DAEMON_NESTED=1 \
            "$PYTHON_BIN" "$SCRIPT_DIR/test_formal_verification.py" --compiler "$CLI2_BIN"
        rm -rf "$fv_cache" "$fv_daemon" 2>/dev/null || true
    ) >"$LOGS_DIR/formal_verification.log" 2>&1 &
    PID_FV=$!
fi
PID_AI=""
if [[ "$SKIP_COMPILER_TEST" -eq 0 || "$SKIP_PIPELINE" -eq 0 ]]; then
    (
        set -euo pipefail
        cd "$ROOT"
        ai_cache="$STAGES_PATH/ai-cache"
        ai_daemon="$STAGES_PATH/ai-daemon"
        mkdir -p "$ai_cache" "$ai_daemon"
        ZENO_LLVM_CLANG="$CLANG_BIN" ZENO_RUNTIME_DIR="$RT2_DIR" \
            ZENO_CACHE_DIR="$ai_cache" ZENO_DAEMON_DIR="$ai_daemon" ZENO_DAEMON_NESTED=1 \
            "$PYTHON_BIN" "$SCRIPT_DIR/test_ai_friendliness.py" --compiler "$CLI2_BIN"
        rm -rf "$ai_cache" "$ai_daemon" 2>/dev/null || true
    ) >"$LOGS_DIR/ai_friendliness.log" 2>&1 &
    PID_AI=$!
fi
PID_CROSS_OS=""
if [[ "$CROSS_OS_MODE" != "none" ]]; then
(
    set -euo pipefail
    cd "$ROOT"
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
            t_cache="$STAGES_PATH/cross-cache-$triple"
            t_daemon="$STAGES_PATH/cross-daemon-$triple"
            mkdir -p "$t_cache" "$t_daemon"
            if [[ "$CROSS_OS_MODE" == "all" ]]; then
                echo "==> check $RUNTIME_ARG ($triple)"
                ZENO_HOST_TRIPLE="$triple" ZENO_CACHE_DIR="$t_cache" ZENO_DAEMON_DIR="$t_daemon" "$CLI2_BIN" check "$RUNTIME_ARG"
            fi
            echo "==> check lib/zeno/std ($triple)"
            ZENO_HOST_TRIPLE="$triple" ZENO_CACHE_DIR="$t_cache" ZENO_DAEMON_DIR="$t_daemon" "$CLI2_BIN" check lib/zeno/std
            ZENO_HOST_TRIPLE="$triple" ZENO_DAEMON_DIR="$t_daemon" "$CLI2_BIN" daemon stop >/dev/null 2>&1 || true
            rm -rf "$t_cache" "$t_daemon" 2>/dev/null || true
        ) >"$LOGS_DIR/cross_$triple.log" 2>&1 &
        CROSS_PIDS+=($!)
    done
    CROSS_FAIL=0
    for idx in "${!CROSS_PIDS[@]}"; do
        triple="${CROSS_TRIPLES[$idx]}"
        rc=0
        wait "${CROSS_PIDS[$idx]}" || rc=$?
        cat "$LOGS_DIR/cross_$triple.log"
        if [[ "$rc" -ne 0 ]]; then
            echo "FAIL: cross-os check ($triple, exit $rc)" >&2
            CROSS_FAIL=1
        fi
    done
    exit "$CROSS_FAIL"
) >"$LOGS_DIR/cross_os_check.log" 2>&1 &
PID_CROSS_OS=$!
fi

STAGE6_FAIL=0
STAGE6_FAILED_SUITES=()
STAGE6_FAILED_LOGS=()
wait_suite() {
    local pid="$1"
    local title="$2"
    local logfile="$3"
    if [[ -z "$pid" ]]; then
        return 0
    fi
    local rc=0
    wait "$pid" || rc=$?
    echo "==> $title"
    cat "$logfile"
    if [[ "$rc" -ne 0 ]]; then
        echo "FAIL: $title (exit $rc)" >&2
        STAGE6_FAIL=1
        STAGE6_FAILED_SUITES+=("$title (exit $rc)")
        STAGE6_FAILED_LOGS+=("$title::$logfile")
    fi
}
wait_suite "$PID_RT" "纯 Zeno 运行时符号校验与烟雾测试 ($RUNTIME_SMOKES)" "$LOGS_DIR/runtime_smoke.log"
wait_suite "$PID_FFI" "C FFI 烟雾测试" "$LOGS_DIR/ffi_smoke.log"
wait_suite "$PID_CTEST" "编译器自身单元测试 (zeno test $COMPILER_LIB_ARG)" "$LOGS_DIR/compiler_test.log"
wait_suite "$PID_FV" "形式化验证、LLVM 检查消除与零 Trust / 零误反驳门禁" "$LOGS_DIR/formal_verification.log"
wait_suite "$PID_AI" "AI 友好度确定性门禁 (test_ai_friendliness.py)" "$LOGS_DIR/ai_friendliness.log"
wait_suite "$PID_CHECK_BENCH" "受影响包 benchmark/ 编译检查 ($CHECK_BENCHMARKS)" "$LOGS_DIR/check_benchmarks.log"
wait_suite "$PID_PIPE" "真实增量、构建复用与公开摘要回归" "$LOGS_DIR/pipeline.log"
wait_suite "$PID_CROSS_OS" "跨平台语义检查 ($CROSS_OS_MODE: Darwin/Linux/Windows-gnu/Windows-msvc)" "$LOGS_DIR/cross_os_check.log"
if [[ "$STAGE6_FAIL" -ne 0 ]]; then
    for entry in "${STAGE6_FAILED_LOGS[@]}"; do
        failed_title="${entry%%::*}"
        failed_log="${entry#*::}"
        echo "----- 失败日志尾部: $failed_title -----" >&2
        tail -n 40 "$failed_log" >&2 || true
    done
    echo "FAIL: 阶段 6 失败项: ${STAGE6_FAILED_SUITES[*]}" >&2
    exit 1
fi
if [[ "$RUNTIME_BENCHES" != "none" ]]; then
    echo "==> 运行时基准门禁 (安静窗口串行执行: $RUNTIME_BENCHES)"
    bash "$ROOT/tests/runtime/run_smoke.sh" --bench-only --benches "$RUNTIME_BENCHES" "$RT2_LIB"
fi
if [[ "$ZENO_BENCHES" != "none" && -n "$ZENO_BENCHES" ]]; then
    IFS=',' read -r -a ZENO_BENCH_PKGS <<<"$ZENO_BENCHES"
    echo "==> Zeno 基准套件验证 (并发编译 + 安静窗口串行执行: ${ZENO_BENCH_PKGS[*]})"
    (
        cd "$ROOT"
        ZENO_RUNTIME_DIR="$RT2_DIR" "$CLI2_BIN" benchmark "${ZENO_BENCH_PKGS[@]}" \
            --release --jobs "$SPEC_JOBS" -- --samples 5 --warmup-ns 5000000 --target-ns 5000000
    )
fi
# The full bootstrap checks cross-generation determinism above. Also check the
# different invariant that edits to this compiler reproduce a clean Debug build.
if [[ "$SINGLE_GEN" -eq 0 && "$COMPILER_ARG" == "apps/zeno-core" ]]; then
    echo "==> 大工程增量与干净 Debug 构建 IR 清单对照"
    (cd "$ROOT" && ZENO_LLVM_CLANG="$CLANG_BIN" ZENO_RUNTIME_DIR="$RT2_DIR" \
        "$PYTHON_BIN" "$SCRIPT_DIR/test_compiler_incremental_ir.py" \
        --compiler "$CLI2_BIN" --project "$ROOT/apps/zeno-core")
fi
BOOT_T6="$SECONDS"

publish_final_artifacts() {
    cp "$CLI2_BIN" "$FINAL_BIN.tmp"
    chmod +x "$FINAL_BIN.tmp"
    mv "$FINAL_BIN.tmp" "$FINAL_BIN"
    cp "$RT2_LIB" "$FINAL_RT.tmp"
    mv "$FINAL_RT.tmp" "$FINAL_RT"
    cp "$RT2_BC" "$FINAL_RT_BC.tmp"
    mv "$FINAL_RT_BC.tmp" "$FINAL_RT_BC"
    echo "PASS: 已发布成品产物:"
    echo "  $FINAL_BIN"
    echo "  $FINAL_RT"
    echo "  $FINAL_RT_BC"
}

install_bootstrap_seed() {
    if [[ "$INSTALL_SEED" -eq 0 ]]; then
        return 0
    fi
    local seed_dir="$HOME/.zeno/bootstrap"
    mkdir -p "$seed_dir"
    cp "$FINAL_BIN" "$seed_dir/zeno.tmp"
    chmod +x "$seed_dir/zeno.tmp"
    mv "$seed_dir/zeno.tmp" "$seed_dir/zeno"
    cp "$FINAL_RT" "$seed_dir/libzeno-runtime.a.tmp"
    mv "$seed_dir/libzeno-runtime.a.tmp" "$seed_dir/libzeno-runtime.a"
    cp "$FINAL_RT_BC" "$seed_dir/libzeno-runtime.bc.tmp"
    mv "$seed_dir/libzeno-runtime.bc.tmp" "$seed_dir/libzeno-runtime.bc"
    echo "PASS: 已固化种子到 $seed_dir/{zeno,libzeno-runtime.a,libzeno-runtime.bc}"
}

print_bootstrap_timings() {
    local now="$SECONDS"
    echo "阶段耗时: stage1=$((BOOT_T1 - BOOT_T0))s stage2=$((BOOT_T2 - BOOT_T1))s stage3=$((BOOT_T3 - BOOT_T2))s stage4=$((BOOT_T4 - BOOT_T3))s stage5=$((BOOT_T5 - BOOT_T4))s gates=$((BOOT_T6 - BOOT_T5))s spec=$((now - BOOT_T6))s total=$((now - BOOT_T0))s"
}

if [[ "$SKIP_SPEC" -eq 1 ]]; then
    echo "==> 已按 --skip-spec 跳过 tests/spec 与 examples 回归"
    publish_final_artifacts
    install_bootstrap_seed
    print_bootstrap_timings
    if [[ "$SINGLE_GEN" -eq 1 ]]; then
        echo "PASS: 零 C++ 单代验证、运行时测试与编译器自测门禁全部通过"
    else
        echo "PASS: 零 C++ 双不动点、运行时测试与编译器自测门禁全部通过"
    fi
    exit 0
fi

SPEC_DRIVER="$SCRIPT_DIR/run_spec_tests.py"
REPORT_DIR="$STAGES_PATH/spec-reports"
mkdir -p "$REPORT_DIR"

SPEC_TARGETS=("zeno2:$CLI2_BIN")
if [[ "$COMPARE_SPEC" -eq 1 ]]; then
    echo "==> 构建跨代独立 CLI (apps/cli，由 zeno3 构建) -> $CLI3_BIN"
    if ! build_standalone_cli "$ZENO3_BIN" "$RT2_DIR" "$CLI3_BIN" "$CLI3_CACHE"; then
        echo "FAIL: 跨代独立 Zeno CLI 构建失败" >&2
        exit 1
    fi
    SPEC_TARGETS+=("zeno3:$CLI3_BIN")
fi

SPEC_EXTRA_ARGS=()
if [[ -n "$SPEC_CATEGORIES_CSV" ]]; then
    SPEC_EXTRA_ARGS+=(--category "$SPEC_CATEGORIES_CSV")
fi
if [[ -n "$SPEC_PACKAGES_CSV" ]]; then
    SPEC_EXTRA_ARGS+=(--packages "$SPEC_PACKAGES_CSV")
fi
if [[ "$SKIP_COMPILER_TEST" -eq 0 && "$COMPARE_SPEC" -eq 0 && "$COMPILER_LIB_ARG" == "compiler/engine" ]]; then
    SPEC_EXTRA_ARGS+=(--exclude-packages compiler)
fi
if [[ "$SPEC_NO_EXAMPLES" -eq 1 ]]; then
    SPEC_EXTRA_ARGS+=(--no-examples)
fi

if [[ "${#SPEC_TARGETS[@]}" -gt 1 && "$SPEC_JOBS" -ge 2 ]]; then
    HALF_SPEC_JOBS=$((SPEC_JOBS / 2))
    if [[ "$HALF_SPEC_JOBS" -lt 1 ]]; then
        HALF_SPEC_JOBS=1
    fi
    echo "==> 并行运行跨代 tests/spec 回归 (zeno2 & zeno3，各 jobs=$HALF_SPEC_JOBS)"
    SPEC_PIDS=()
    SPEC_LABELS=()
    for pair in "${SPEC_TARGETS[@]}"; do
        label="${pair%%:*}"
        compiler="${pair#*:}"
        report="$REPORT_DIR/spec-$label.json"
        spec_cache="$STAGES_PATH/spec-cache-$label"
        spec_daemon="$STAGES_PATH/spec-daemon-$label"
        mkdir -p "$spec_cache" "$spec_daemon"
        (
            cd "$ROOT" && ZENO_RUNTIME_DIR="$RT2_DIR" ZENO_CACHE_DIR="$spec_cache" ZENO_DAEMON_DIR="$spec_daemon" \
                "$PYTHON_BIN" "$SPEC_DRIVER" \
                --compiler "$compiler" --timeout "$SPEC_TIMEOUT" --jobs "$HALF_SPEC_JOBS" \
                ${SPEC_EXTRA_ARGS[@]+"${SPEC_EXTRA_ARGS[@]}"} --report "$report"
            rc=$?
            ZENO_DAEMON_DIR="$spec_daemon" "$compiler" daemon stop >/dev/null 2>&1 || true
            rm -rf "$spec_cache" "$spec_daemon" 2>/dev/null || true
            exit "$rc"
        ) >"$LOGS_DIR/spec-$label.log" 2>&1 &
        SPEC_PIDS+=($!)
        SPEC_LABELS+=("$label")
    done
    SPEC_FAIL=0
    for idx in "${!SPEC_PIDS[@]}"; do
        label="${SPEC_LABELS[$idx]}"
        rc=0
        wait "${SPEC_PIDS[$idx]}" || rc=$?
        echo "==> 跨代回归 ($label)"
        cat "$LOGS_DIR/spec-$label.log"
        if [[ "$rc" -ne 0 ]]; then
            echo "FAIL: 跨代回归 ($label, exit $rc)" >&2
            SPEC_FAIL=1
        fi
    done
    if [[ "$SPEC_FAIL" -ne 0 ]]; then
        exit 1
    fi
else
    for pair in "${SPEC_TARGETS[@]}"; do
        label="${pair%%:*}"
        compiler="${pair#*:}"
        report="$REPORT_DIR/spec-$label.json"
        echo "==> 使用零 C++ $label 运行 tests/spec、包级测试与 examples (jobs=$SPEC_JOBS)"
        (cd "$ROOT" && ZENO_RUNTIME_DIR="$RT2_DIR" "$PYTHON_BIN" "$SPEC_DRIVER" \
            --compiler "$compiler" --timeout "$SPEC_TIMEOUT" --jobs "$SPEC_JOBS" \
            ${SPEC_EXTRA_ARGS[@]+"${SPEC_EXTRA_ARGS[@]}"} --report "$report")
    done
fi

if [[ "$COMPARE_SPEC" -eq 1 ]]; then
echo "==> 比较 zeno2 与 zeno3 的 tests/spec JSON 诊断输出（字节级一致）"
"$PYTHON_BIN" - "$REPORT_DIR/spec-zeno2.json" "$REPORT_DIR/spec-zeno3.json" <<'PY'
import json
import sys

DIAGNOSTIC_KINDS = {"test", "check", "manifest-check", "package-check"}

def load(path):
    with open(path, "r", encoding="utf-8") as handle:
        return json.load(handle)

def case_map(report):
    return {
        (c.get("category"), c.get("name"), c.get("path")): c
        for c in report.get("cases", [])
        if str(c.get("path", "")).startswith("tests/spec/")
    }

def diag_seq(case):
    return [
        (cmd.get("kind"), cmd.get("returncode"), cmd.get("stdout_sha256"))
        for cmd in case.get("commands", [])
        if cmd.get("kind") in DIAGNOSTIC_KINDS
    ]

left = case_map(load(sys.argv[1]))
right = case_map(load(sys.argv[2]))
mismatches = []
for key in sorted(set(left) | set(right)):
    if key not in left or key not in right:
        mismatches.append(f"用例集合不一致: {key}")
    elif left[key].get("status") != right[key].get("status"):
        mismatches.append(f"状态不一致: {key}")
    elif diag_seq(left[key]) != diag_seq(right[key]):
        mismatches.append(f"JSON 诊断不一致: {key}")

if mismatches:
    for item in mismatches:
        print(f"FAIL: {item}", file=sys.stderr)
    sys.exit(1)

print(f"PASS: zeno2 与 zeno3 在 {len(left)} 个 tests/spec 用例上 JSON 诊断字节级完全一致")
PY
fi

publish_final_artifacts
install_bootstrap_seed
print_bootstrap_timings
if [[ "$SINGLE_GEN" -eq 1 ]]; then
    echo "PASS: Zeno 零 C++ 单代验证（Release 种子编译当前源码）、4/4 运行时测试、编译器自测与全量规格验收全部通过！"
else
    echo "PASS: Zeno 零 C++ 双不动点自举、4/4 运行时测试、编译器自测与全量规格验收全部通过！"
fi
