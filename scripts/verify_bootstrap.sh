#!/usr/bin/env bash
# 三代自举不动点门禁（CLI_CONTRACT.md 第 5 节）。
#
# 默认链路：
#   zeno0 -> zeno1
#   zeno1 -> stage2.ll + zeno2
#   zeno2 -> stage3.ll + zeno3
#   stage2.ll 与 stage3.ll 字节级一致
#   用 zeno0 / zeno1 / zeno2 分别跑 tests/spec 与 examples，并比较 JSON 诊断输出
#
# 用法：
#   scripts/verify_bootstrap.sh [--zeno0 PATH] [--stage1 DIR] [--out DIR] [--skip-spec]
#
# 可用环境变量 ZENO0 指定初始编译器，PYTHON 指定 Python 解释器（默认 python3）。

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"

ZENO0="${ZENO0:-}"
STAGE1_ARG="compiler/stage1"
OUT_ARG="out/bootstrap"
SKIP_SPEC=0
PYTHON_BIN="${PYTHON:-python3}"

usage() {
    cat <<'EOF'
用法: scripts/verify_bootstrap.sh [选项]

选项:
  --zeno0 PATH    初始 Stage 0 编译器路径（默认读取 ZENO0 环境变量，再查找
                  build/zeno0、out/zeno0 与 PATH 中的 zeno0）
  --stage1 DIR    Stage 1 Zeno 包目录（默认 compiler/stage1）
  --out DIR       自举产物与测试报告输出目录（默认 out/bootstrap）
  --skip-spec     只执行构建与 .ll 不动点比对，跳过 tests/spec 跨代差分类
  -h, --help      显示本帮助

退出码: 0 通过；1 构建/不动点/规格测试失败；2 参数或前置条件缺失。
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

run_step() {
    echo "==> $*"
    if ! (cd "$ROOT" && "$@"); then
        echo "错误: 命令失败: $*" >&2
        exit 1
    fi
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --zeno0)
            if [[ $# -lt 2 ]]; then
                echo "错误: --zeno0 需要一个路径参数" >&2
                exit 2
            fi
            ZENO0="$2"
            shift 2
            ;;
        --zeno0=*)
            ZENO0="${1#*=}"
            shift
            ;;
        --stage1)
            if [[ $# -lt 2 ]]; then
                echo "错误: --stage1 需要一个目录参数" >&2
                exit 2
            fi
            STAGE1_ARG="$2"
            shift 2
            ;;
        --stage1=*)
            STAGE1_ARG="${1#*=}"
            shift
            ;;
        --out)
            if [[ $# -lt 2 ]]; then
                echo "错误: --out 需要一个目录参数" >&2
                exit 2
            fi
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
    echo "错误: 找不到 Python 解释器: $PYTHON_BIN（跨代测试与 SHA-256 计算需要 Python 3）" >&2
    exit 2
fi

if [[ -z "$ZENO0" ]]; then
    for candidate in \
        "$ROOT/build/zeno0" \
        "$ROOT/out/zeno0" \
        "$ROOT/out/bootstrap/zeno0" \
        "$ROOT/build/zeno" \
        "$ROOT/out/zeno"; do
        if [[ -x "$candidate" ]]; then
            ZENO0="$candidate"
            break
        fi
    done
fi

if [[ -z "$ZENO0" ]]; then
    if command -v zeno0 >/dev/null 2>&1; then
        ZENO0="$(command -v zeno0)"
    elif command -v zeno >/dev/null 2>&1; then
        ZENO0="$(command -v zeno)"
    fi
fi

if [[ -z "$ZENO0" ]]; then
    echo "错误: 未找到 zeno0 编译器；请用 --zeno0 <path> 或 ZENO0=<path> 指定。" >&2
    echo "       可先构建 Stage 0 驱动，或把本脚本作为 M4 CI 门禁运行。" >&2
    exit 2
fi

ZENO0_ABS="$(resolve_exec_path "$ZENO0" || true)"
if [[ -z "$ZENO0_ABS" || ! -x "$ZENO0_ABS" ]]; then
    echo "错误: zeno0 路径不存在或不可执行: $ZENO0" >&2
    exit 2
fi

if [[ "$STAGE1_ARG" = /* ]]; then
    STAGE1_PATH="$STAGE1_ARG"
else
    STAGE1_PATH="$ROOT/$STAGE1_ARG"
fi
if [[ ! -d "$STAGE1_PATH" ]]; then
    echo "错误: Stage 1 源码目录不存在: $STAGE1_ARG" >&2
    echo "       M4 三代不动点门禁需要 compiler/stage1（Stage 1 用 Zeno 实现）。" >&2
    exit 2
fi

if [[ "$OUT_ARG" = /* ]]; then
    OUT_PATH="$OUT_ARG"
else
    OUT_PATH="$ROOT/$OUT_ARG"
fi
mkdir -p "$OUT_PATH"

ZENO1_BIN="$OUT_PATH/zeno1"
ZENO2_BIN="$OUT_PATH/zeno2"
ZENO3_BIN="$OUT_PATH/zeno3"
STAGE2_LL="$OUT_PATH/stage2.ll"
STAGE3_LL="$OUT_PATH/stage3.ll"

echo "Zeno 三代自举验证"
echo "  repo:   $ROOT"
echo "  zeno0:  $ZENO0_ABS"
echo "  stage1: $STAGE1_ARG"
echo "  out:    $OUT_PATH"

# 1. zeno0 -> zeno1
run_step "$ZENO0_ABS" build "$STAGE1_ARG" --release -o "$OUT_ARG/zeno1"
if [[ ! -x "$ZENO1_BIN" ]]; then
    echo "错误: zeno0 未生成可执行的 zeno1: $ZENO1_BIN" >&2
    exit 1
fi

# 2. zeno1 -> stage2.ll + zeno2
run_step "$ZENO1_BIN" build "$STAGE1_ARG" --release --emit llvm-ir -o "$OUT_ARG/stage2.ll"
if [[ ! -s "$STAGE2_LL" ]]; then
    echo "错误: zeno1 未生成非空 stage2.ll: $STAGE2_LL" >&2
    exit 1
fi
run_step "$ZENO1_BIN" build "$STAGE1_ARG" --release -o "$OUT_ARG/zeno2"
if [[ ! -x "$ZENO2_BIN" ]]; then
    echo "错误: zeno1 未生成可执行的 zeno2: $ZENO2_BIN" >&2
    exit 1
fi

# 3. zeno2 -> stage3.ll + zeno3
run_step "$ZENO2_BIN" build "$STAGE1_ARG" --release --emit llvm-ir -o "$OUT_ARG/stage3.ll"
if [[ ! -s "$STAGE3_LL" ]]; then
    echo "错误: zeno2 未生成非空 stage3.ll: $STAGE3_LL" >&2
    exit 1
fi
run_step "$ZENO2_BIN" build "$STAGE1_ARG" --release -o "$OUT_ARG/zeno3"
if [[ ! -x "$ZENO3_BIN" ]]; then
    echo "错误: zeno2 未生成可执行的 zeno3: $ZENO3_BIN" >&2
    exit 1
fi

# 4. 不动点门禁：stage2.ll 与 stage3.ll 字节级完全一致
echo "==> 不动点门禁: cmp $OUT_ARG/stage2.ll $OUT_ARG/stage3.ll"
STAGE2_SHA="$(sha256_file "$STAGE2_LL")"
STAGE3_SHA="$(sha256_file "$STAGE3_LL")"
if cmp -s "$STAGE2_LL" "$STAGE3_LL"; then
    echo "PASS: stage2.ll 与 stage3.ll 字节级一致"
    echo "  sha256: $STAGE2_SHA"
else
    echo "FAIL: stage2.ll 与 stage3.ll 字节不一致（未达成三代不动点）" >&2
    echo "  stage2.ll sha256: $STAGE2_SHA" >&2
    echo "  stage3.ll sha256: $STAGE3_SHA" >&2
    exit 1
fi

if [[ "$SKIP_SPEC" -eq 1 ]]; then
    echo "==> 已按 --skip-spec 跳过 tests/spec 与 examples 跨代差分"
    echo "PASS: 三代构建与 LLVM IR 不动点门禁通过"
    exit 0
fi

SPEC_DRIVER="$SCRIPT_DIR/run_spec_tests.py"
if [[ ! -f "$SPEC_DRIVER" ]]; then
    echo "错误: 缺少统一测试驱动: $SPEC_DRIVER" >&2
    exit 2
fi

# 5. 分别用 zeno0 / zeno1 / zeno2 运行 tests/spec 与 examples
REPORT_DIR="$OUT_PATH/spec-reports"
mkdir -p "$REPORT_DIR"
SPEC_COMPILERS=("$ZENO0_ABS" "$ZENO1_BIN" "$ZENO2_BIN")
SPEC_LABELS=(zeno0 zeno1 zeno2)
REPORTS=()

for index in 0 1 2; do
    label="${SPEC_LABELS[$index]}"
    compiler="${SPEC_COMPILERS[$index]}"
    if [[ ! -x "$compiler" ]]; then
        echo "错误: $label 编译器不可执行: $compiler" >&2
        exit 1
    fi
    report="$REPORT_DIR/spec-$label.json"
    REPORTS+=("$report")
    echo "==> 使用 $label 运行 tests/spec 与 examples: $compiler"
    if ! (cd "$ROOT" && "$PYTHON_BIN" "$SPEC_DRIVER" --compiler "$compiler" --report "$report"); then
        echo "错误: $label 的 tests/spec 或 examples 未通过" >&2
        exit 1
    fi
done

# 6. 比较三代 JSON 诊断输出与退出码（逐字节，以 stdout SHA-256 校验）
echo "==> 比较 zeno0 / zeno1 / zeno2 的 tests/spec JSON 诊断输出"
if ! "$PYTHON_BIN" - "${REPORTS[0]}" "${REPORTS[1]}" "${REPORTS[2]}" <<'PY'
import json
import sys

labels = ("zeno0", "zeno1", "zeno2")
paths = sys.argv[1:]
DIAGNOSTIC_KINDS = {"test", "check", "manifest-check", "package-check"}

def load(path):
    with open(path, "r", encoding="utf-8") as handle:
        return json.load(handle)

def case_key(case):
    return (case.get("category"), case.get("name"), case.get("path"))

def diagnostic_sequence(case):
    sequence = []
    for command in case.get("commands", []):
        if command.get("kind") in DIAGNOSTIC_KINDS:
            sequence.append(
                (
                    command.get("kind"),
                    command.get("returncode"),
                    command.get("stdout_sha256"),
                )
            )
    return sequence

reports = {}
for label, path in zip(labels, paths):
    reports[label] = load(path)

baseline_label = labels[0]
baseline_cases = {
    case_key(case): case
    for case in reports[baseline_label].get("cases", [])
    if str(case.get("path", "")).startswith("tests/spec/")
}
mismatches = []

for label in labels[1:]:
    current_cases = {
        case_key(case): case
        for case in reports[label].get("cases", [])
        if str(case.get("path", "")).startswith("tests/spec/")
    }
    missing = sorted(set(baseline_cases) - set(current_cases))
    extra = sorted(set(current_cases) - set(baseline_cases))
    for key in missing:
        mismatches.append(f"{label}: 缺少用例 {key[0]}/{key[1]}")
    for key in extra:
        mismatches.append(f"{label}: 多出用例 {key[0]}/{key[1]}")

    for key in sorted(set(baseline_cases) & set(current_cases)):
        left = baseline_cases[key]
        right = current_cases[key]
        label_text = f"{key[0]}/{key[1]}"
        if left.get("status") != right.get("status"):
            mismatches.append(
                f"{label_text}: 状态不一致 {baseline_label}={left.get('status')} "
                f"{label}={right.get('status')}"
            )
            continue
        left_seq = diagnostic_sequence(left)
        right_seq = diagnostic_sequence(right)
        if left_seq != right_seq:
            mismatches.append(
                f"{label_text}: JSON 诊断输出或退出码不一致 "
                f"{baseline_label}={left_seq} {label}={right_seq}"
            )

if mismatches:
    print("FAIL: 三代 tests/spec JSON 诊断输出不一致:", file=sys.stderr)
    for mismatch in mismatches[:40]:
        print(f"  - {mismatch}", file=sys.stderr)
    if len(mismatches) > 40:
        print(f"  ... 共 {len(mismatches)} 项差异", file=sys.stderr)
    sys.exit(1)

print(
    f"PASS: {len(baseline_cases)} 项 tests/spec 用例的 JSON 诊断输出与退出码"
    "在 zeno0 / zeno1 / zeno2 三代间逐字节一致"
)
PY
then
    exit 1
fi

echo "PASS: 三代自举不动点、tests/spec 与 examples 门禁全部通过"
