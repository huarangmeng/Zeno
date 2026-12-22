#!/usr/bin/env bash
# Zeno 零 C++ 双不动点自举验证门禁（M5 完全自举）。
#
# 默认链路（中间各代产物收拢在 out/bootstrap/stages/）：
#   seed (或从 archive/stage0 冷启动构建 zeno0)
#     -> stages/zeno1
#     -> stages/runtime1.ll + stages/libzeno-runtime1.a  (纯 Zeno 运行时)
#     -> stages/compiler2.ll + stages/zeno2              (零 C++ 编译器)
#     -> stages/runtime2.ll + stages/libzeno-runtime2.a  (纯 Zeno 运行时复编)
#     -> stages/compiler3.ll + stages/zeno3              (零 C++ 编译器复编)
#   门禁断言：
#     1. runtime1.ll == runtime2.ll   (运行时字节级不动点)
#     2. compiler2.ll == compiler3.ll (编译器字节级不动点)
#     3. zeno2 / zeno3 零 libc++ / libstdc++ 依赖
#     4. tests/runtime/run_smoke.sh 4/4 运行时测试通过（106/106 runtime.<mod>.<name> 符号）
#     5. zeno test compiler 编译器自身全部单元测试通过
#     6. zeno2 / zeno3 均通过全量 tests/spec + package-tests + examples 且 JSON 诊断字节一致
#   最终发布无后缀产物：
#     out/bootstrap/zeno
#     out/bootstrap/libzeno-runtime.a
#
# 用法：
#   scripts/verify_bootstrap.sh [--seed PATH] [--seed-runtime PATH] [--from-stage0]
#                               [--compiler DIR] [--runtime DIR] [--out DIR] [--skip-spec]

set -euo pipefail

export PATH="/opt/homebrew/bin:/usr/local/bin:$PATH"

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"

SEED_BIN="${ZENO_SEED:-${ZENO0:-}}"
SEED_RUNTIME="${ZENO_SEED_RUNTIME:-}"
FORCE_STAGE0=0
INSTALL_SEED=0
COMPILER_ARG="compiler"
RUNTIME_ARG="runtime"
OUT_ARG="out/bootstrap"
SKIP_SPEC=0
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
用法: scripts/verify_bootstrap.sh [选项]

选项:
  --seed PATH          已有种子编译器路径（兼容 --zeno0 / ZENO_SEED / ZENO0）
  --seed-runtime PATH  种子编译器链接用运行时静态库（若未指定则自动探测）
  --from-stage0        忽略本地种子，直接从 archive/stage0 冷启动构建初始编译器
  --compiler DIR       Zeno 编译器源码包目录（默认 compiler）
  --runtime DIR        Zeno 运行时源码包目录（默认 runtime）
  --out DIR            自举产物与测试报告输出目录（默认 out/bootstrap）
  --skip-spec          只执行双不动点、零 C++ 校验、运行时测试与编译器自测，跳过 tests/spec 回归
  --install-seed       验收通过后将无后缀 zeno 与 libzeno-runtime.a 安装到 ~/.zeno/bootstrap/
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
    if printf '%s\n' "$libs" | grep -Eq 'libc\+\+|libstdc\+\+'; then
        echo "FAIL: $label 仍链接了 C++ 运行时库！" >&2
        exit 1
    fi
    echo "PASS: $label 零 C++ 运行时依赖"
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --seed|--zeno0)
            [[ $# -ge 2 ]] || { echo "错误: $1 需要路径参数" >&2; exit 2; }
            SEED_BIN="$2"
            shift 2
            ;;
        --seed=*|--zeno0=*)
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
        --from-stage0)
            FORCE_STAGE0=1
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
        --skip-spec)
            SKIP_SPEC=1
            shift
            ;;
        --install-seed)
            INSTALL_SEED=1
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

if [[ "$FORCE_STAGE0" -eq 0 && -z "$SEED_BIN" ]]; then
    for candidate in \
        "$HOME/.zeno/bootstrap/zeno" \
        "$ROOT/out/bootstrap/zeno" \
        "$ROOT/out/release/zeno"; do
        if [[ -x "$candidate" ]]; then
            SEED_BIN="$candidate"
            break
        fi
    done
fi

if [[ "$FORCE_STAGE0" -eq 1 || -z "$SEED_BIN" ]]; then
    if [[ ! -d "$ROOT/archive/stage0/compiler" || ! -d "$ROOT/archive/stage0/runtime" ]]; then
        echo "错误: 未提供 --seed 且 archive/stage0 目录不完整" >&2
        exit 2
    fi
    STAGE0_BUILD="$STAGES_PATH/stage0-build"
    echo "==> 未指定种子编译器，正在从 archive/stage0 冷启动构建初始种子"
    if command -v cmake >/dev/null 2>&1; then
        cmake -S "$ROOT/archive/stage0" -B "$STAGE0_BUILD" \
            -DCMAKE_BUILD_TYPE=Release \
            -DBUILD_TESTING=OFF \
            -DZENO_LLVM_CLANG="$CLANG_BIN"
        cmake --build "$STAGE0_BUILD" --parallel --target zeno zeno-stage0-runtime-hosted
        SEED_BIN="$STAGE0_BUILD/compiler/zeno"
        SEED_RUNTIME="$STAGE0_BUILD/runtime/libzeno-stage0-runtime-hosted.a"
    else
        CXX_BIN="${CXX:-clang++}"
        JOBS="$(sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 4)"
        mkdir -p "$STAGE0_BUILD/rt_obj" "$STAGE0_BUILD/comp_obj" "$STAGE0_BUILD/runtime" "$STAGE0_BUILD/compiler"
        echo "    (未检测到 cmake，直接使用 $CXX_BIN 并行构建冷启动种子)"
        printf '%s\n' \
            allocator.cpp collections.cpp failure_abort.cpp failure_trap.cpp \
            host_os.cpp sync.cpp task.cpp thread.cpp \
        | xargs -P "$JOBS" -I{} sh -c \
            '"$1" -std=c++20 -O2 -pthread -I"$2/archive/stage0/runtime" -c "$2/archive/stage0/runtime/$3" -o "$4/rt_obj/$3.o"' \
            _ "$CXX_BIN" "$ROOT" {} "$STAGE0_BUILD"
        rm -f "$STAGE0_BUILD/runtime/libzeno-stage0-runtime-hosted.a"
        ar rcs "$STAGE0_BUILD/runtime/libzeno-stage0-runtime-hosted.a" "$STAGE0_BUILD"/rt_obj/*.o

        (cd "$ROOT/archive/stage0/compiler/src" && printf '%s\n' *.cpp) \
        | xargs -P "$JOBS" -I{} sh -c \
            '"$1" -std=c++20 -O2 -pthread -DZENO_SOURCE_DIR="\"$2\"" -DZENO_LLVM_CLANG="\"$3\"" -c "$2/archive/stage0/compiler/src/$4" -o "$5/comp_obj/$4.o"' \
            _ "$CXX_BIN" "$ROOT" "$CLANG_BIN" {} "$STAGE0_BUILD"
        "$CXX_BIN" -std=c++20 -O2 -pthread "$STAGE0_BUILD"/comp_obj/*.o -o "$STAGE0_BUILD/compiler/zeno"
        SEED_BIN="$STAGE0_BUILD/compiler/zeno"
        SEED_RUNTIME="$STAGE0_BUILD/runtime/libzeno-stage0-runtime-hosted.a"
    fi
fi

SEED_ABS="$(resolve_exec_path "$SEED_BIN" || true)"
if [[ -z "$SEED_ABS" || ! -x "$SEED_ABS" ]]; then
    echo "错误: 种子编译器不可执行: $SEED_BIN" >&2
    exit 2
fi

if [[ -z "$SEED_RUNTIME" ]]; then
    SEED_DIR="$(dirname "$SEED_ABS")"
    for rt_candidate in \
        "$SEED_DIR/libzeno-runtime.a" \
        "$SEED_DIR/../lib/libzeno-runtime.a" \
        "$SEED_DIR/../runtime/libzeno-stage0-runtime-hosted.a"; do
        if [[ -f "$rt_candidate" ]]; then
            SEED_RUNTIME="$rt_candidate"
            break
        fi
    done
fi

ZENO1_BIN="$STAGES_PATH/zeno1"
ZENO2_BIN="$STAGES_PATH/zeno2"
ZENO3_BIN="$STAGES_PATH/zeno3"
RT1_LL="$STAGES_PATH/runtime1.ll"
RT2_LL="$STAGES_PATH/runtime2.ll"
RT1_OBJ="$STAGES_PATH/runtime1.o"
RT2_OBJ="$STAGES_PATH/runtime2.o"
RT1_LIB="$STAGES_PATH/libzeno-runtime1.a"
RT2_LIB="$STAGES_PATH/libzeno-runtime2.a"
COMP2_LL="$STAGES_PATH/compiler2.ll"
COMP3_LL="$STAGES_PATH/compiler3.ll"
FINAL_BIN="$OUT_PATH/zeno"
FINAL_RT="$OUT_PATH/libzeno-runtime.a"

echo "Zeno 零 C++ 双不动点自举验证"
echo "  repo:         $ROOT"
echo "  seed:         $SEED_ABS"
echo "  seed runtime: ${SEED_RUNTIME:-<auto>}"
echo "  compiler:     $COMPILER_ARG"
echo "  runtime:      $RUNTIME_ARG"
echo "  out:          $OUT_PATH"

# 1. seed -> zeno1
echo "==> [1/6] seed 编译 $COMPILER_ARG -> zeno1"
(
    cd "$ROOT"
    if [[ -n "$SEED_RUNTIME" ]]; then
        ZENO_RUNTIME_LIB="$SEED_RUNTIME" ZENO_STAGE0_RUNTIME_LIB="$SEED_RUNTIME" \
            "$SEED_ABS" build "$COMPILER_ARG" --release -o "$ZENO1_BIN"
    else
        "$SEED_ABS" build "$COMPILER_ARG" --release -o "$ZENO1_BIN"
    fi
)

# 2. zeno1 -> runtime1.ll + libzeno-runtime1.a
echo "==> [2/6] zeno1 编译纯 Zeno 运行时 $RUNTIME_ARG -> runtime1.ll + libzeno-runtime1.a"
(
    cd "$ROOT"
    "$ZENO1_BIN" build "$RUNTIME_ARG" --release --emit llvm-ir -o "$RT1_LL"
    "$ZENO1_BIN" build "$RUNTIME_ARG" --release --emit obj -o "$RT1_OBJ"
    rm -f "$RT1_LIB"
    ar rcs "$RT1_LIB" "$RT1_OBJ"
)

# 3. zeno1 + libzeno-runtime1.a -> compiler2.ll + 零 C++ zeno2
echo "==> [3/6] zeno1 链接纯 Zeno 运行时编译 $COMPILER_ARG -> compiler2.ll + zeno2"
(
    cd "$ROOT"
    ZENO_RUNTIME_LIB="$RT1_LIB" "$ZENO1_BIN" build "$COMPILER_ARG" --release --emit llvm-ir -o "$COMP2_LL"
    ZENO_RUNTIME_LIB="$RT1_LIB" "$ZENO1_BIN" build "$COMPILER_ARG" --release -o "$ZENO2_BIN"
)

# 4. zeno2 -> runtime2.ll + libzeno-runtime2.a
echo "==> [4/6] zeno2 复编纯 Zeno 运行时 $RUNTIME_ARG -> runtime2.ll + libzeno-runtime2.a"
(
    cd "$ROOT"
    "$ZENO2_BIN" build "$RUNTIME_ARG" --release --emit llvm-ir -o "$RT2_LL"
    "$ZENO2_BIN" build "$RUNTIME_ARG" --release --emit obj -o "$RT2_OBJ"
    rm -f "$RT2_LIB"
    ar rcs "$RT2_LIB" "$RT2_OBJ"
)

# 5. zeno2 + libzeno-runtime2.a -> compiler3.ll + 零 C++ zeno3
echo "==> [5/6] zeno2 链接纯 Zeno 运行时复编 $COMPILER_ARG -> compiler3.ll + zeno3"
(
    cd "$ROOT"
    ZENO_RUNTIME_LIB="$RT2_LIB" "$ZENO2_BIN" build "$COMPILER_ARG" --release --emit llvm-ir -o "$COMP3_LL"
    ZENO_RUNTIME_LIB="$RT2_LIB" "$ZENO2_BIN" build "$COMPILER_ARG" --release -o "$ZENO3_BIN"
)

# 6. 双不动点 + 零 C++ 链接 + 运行时测试
echo "==> [6/6] 双不动点、零 C++ 依赖与运行时测试门禁"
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

check_zero_cpp_linkage "$ZENO2_BIN" "zeno2"
check_zero_cpp_linkage "$ZENO3_BIN" "zeno3"

bash "$ROOT/tests/runtime/run_smoke.sh" "$RT2_LIB"

echo "==> 运行编译器自身单元测试 (zeno test $COMPILER_ARG)"
(cd "$ROOT" && ZENO_RUNTIME_LIB="$RT2_LIB" "$ZENO2_BIN" test "$COMPILER_ARG")

publish_final_artifacts() {
    cp "$SCRIPT_DIR/zeno_driver.py" "$OUT_PATH/zeno_driver.py.tmp"
    mv "$OUT_PATH/zeno_driver.py.tmp" "$OUT_PATH/zeno_driver.py"
    cp "$ZENO2_BIN" "$FINAL_BIN.tmp"
    chmod +x "$FINAL_BIN.tmp"
    mv "$FINAL_BIN.tmp" "$FINAL_BIN"
    cp "$RT2_LIB" "$FINAL_RT.tmp"
    mv "$FINAL_RT.tmp" "$FINAL_RT"
    echo "PASS: 已发布成品产物:"
    echo "  $FINAL_BIN"
    echo "  $FINAL_RT"
}

install_bootstrap_seed() {
    if [[ "$INSTALL_SEED" -eq 0 ]]; then
        return 0
    fi
    local seed_dir="$HOME/.zeno/bootstrap"
    mkdir -p "$seed_dir"
    cp "$SCRIPT_DIR/zeno_driver.py" "$seed_dir/zeno_driver.py.tmp"
    mv "$seed_dir/zeno_driver.py.tmp" "$seed_dir/zeno_driver.py"
    cp "$FINAL_BIN" "$seed_dir/zeno.tmp"
    chmod +x "$seed_dir/zeno.tmp"
    mv "$seed_dir/zeno.tmp" "$seed_dir/zeno"
    cp "$FINAL_RT" "$seed_dir/libzeno-runtime.a.tmp"
    mv "$seed_dir/libzeno-runtime.a.tmp" "$seed_dir/libzeno-runtime.a"
    echo "PASS: 已固化种子到 $seed_dir/zeno 与 $seed_dir/libzeno-runtime.a"
}

if [[ "$SKIP_SPEC" -eq 1 ]]; then
    echo "==> 已按 --skip-spec 跳过 tests/spec 与 examples 回归"
    publish_final_artifacts
    install_bootstrap_seed
    echo "PASS: 零 C++ 双不动点、运行时测试与编译器自测门禁全部通过"
    exit 0
fi

SPEC_DRIVER="$SCRIPT_DIR/run_spec_tests.py"
REPORT_DIR="$STAGES_PATH/spec-reports"
mkdir -p "$REPORT_DIR"

for pair in "zeno2:$ZENO2_BIN" "zeno3:$ZENO3_BIN"; do
    label="${pair%%:*}"
    compiler="${pair#*:}"
    report="$REPORT_DIR/spec-$label.json"
    echo "==> 使用零 C++ $label 运行全量 tests/spec、包级测试与 examples"
    (cd "$ROOT" && ZENO_RUNTIME_LIB="$RT2_LIB" "$PYTHON_BIN" "$SPEC_DRIVER" --compiler "$compiler" --report "$report")
done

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

publish_final_artifacts
install_bootstrap_seed
echo "PASS: Zeno 零 C++ 双不动点自举、4/4 运行时测试、编译器自测与全量规格验收全部通过！"
