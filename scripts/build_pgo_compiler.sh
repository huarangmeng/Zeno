#!/usr/bin/env bash
# Phase 1.5: Two-stage self-hosted LLVM PGO compiler build.
#
# Stage 1: Builds an instrumented Release compiler (`ZENO_PGO_GENERATE`).
# Stage 2: Runs real compiler workloads (`check compiler/engine`, `test compiler/engine`,
#          `build apps/cli`) to collect `.profraw`, merges via
#          `llvm-profdata`, and rebuilds the final PGO-optimized Release
#          compiler (`ZENO_PGO_USE`).
#
# Usage:
#   scripts/build_pgo_compiler.sh [--seed PATH] [--runtime-dir DIR] [--jobs N] [-o out/release/zeno-pgo]

set -euo pipefail

export PATH="/opt/homebrew/bin:/usr/local/bin:$PATH"
export ZENO_DAEMON_NESTED=1
if [[ "$(uname -s)" == Darwin ]]; then
    ulimit -S -s hard
fi

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SEED_BIN="${ZENO_SEED:-$ROOT/out/debug/zeno}"
RUNTIME_DIR="${ZENO_RUNTIME_DIR:-$ROOT/out/debug}"
OUT_BIN="$ROOT/out/release/zeno-pgo"
WORK_DIR="$ROOT/out/pgo-work"
JOBS_ARGS=()

while [[ $# -gt 0 ]]; do
    case "$1" in
        --seed) SEED_BIN="$2"; shift 2 ;;
        --runtime-dir) RUNTIME_DIR="$2"; shift 2 ;;
        --jobs|-j) JOBS_ARGS=(--jobs "$2"); shift 2 ;;
        -o|--out) OUT_BIN="$2"; shift 2 ;;
        --work-dir) WORK_DIR="$2"; shift 2 ;;
        -h|--help)
            sed -n '2,12p' "$0"
            exit 0
            ;;
        *) echo "unknown option: $1" >&2; exit 2 ;;
    esac
done

if [[ -n "${ZENO_LLVM_CLANG:-}" ]]; then
    CLANG_BIN="$ZENO_LLVM_CLANG"
elif [[ -x /opt/homebrew/opt/llvm@23/bin/clang ]]; then
    CLANG_BIN="/opt/homebrew/opt/llvm@23/bin/clang"
elif [[ -x /opt/homebrew/opt/llvm/bin/clang ]]; then
    CLANG_BIN="/opt/homebrew/opt/llvm/bin/clang"
else
    CLANG_BIN="clang"
fi
export ZENO_LLVM_CLANG="$CLANG_BIN"

LLVM_BIN_DIR="$(cd "$(dirname "$CLANG_BIN")" && pwd)"
PROFDATA_BIN="${LLVM_PROFDATA:-$LLVM_BIN_DIR/llvm-profdata}"
if [[ ! -x "$PROFDATA_BIN" ]]; then
    PROFDATA_BIN="$(command -v llvm-profdata || true)"
fi
if [[ -z "$PROFDATA_BIN" ]]; then
    echo "error: llvm-profdata not found (set LLVM_PROFDATA or install llvm)" >&2
    exit 1
fi

if [[ ! -x "$SEED_BIN" ]]; then
    echo "error: seed compiler not found at $SEED_BIN" >&2
    exit 1
fi

rm -rf "$WORK_DIR"
mkdir -p "$WORK_DIR/profraw" "$WORK_DIR/train-cache" "$(dirname "$OUT_BIN")"

echo "==> [PGO 1/3] Building instrumented Release compiler"
ZENO_RUNTIME_DIR="$RUNTIME_DIR" \
ZENO_PGO_GENERATE="$WORK_DIR/profraw" \
    "$SEED_BIN" build "$ROOT/apps/cli" --release "${JOBS_ARGS[@]}" --cache-dir "$WORK_DIR/gen-cache" -o "$WORK_DIR/zeno-instr"

echo "==> [PGO 2/3] Collecting profile data on self-check, self-test, debug & release self-build"
ZENO_RUNTIME_DIR="$RUNTIME_DIR" \
    "$WORK_DIR/zeno-instr" check "$ROOT/compiler/engine" "${JOBS_ARGS[@]}" --cache-dir "$WORK_DIR/train-check-cache"
ZENO_RUNTIME_DIR="$RUNTIME_DIR" \
    "$WORK_DIR/zeno-instr" check "$ROOT/compiler/verify" "${JOBS_ARGS[@]}" --cache-dir "$WORK_DIR/train-verify-cache"
ZENO_RUNTIME_DIR="$RUNTIME_DIR" \
    "$WORK_DIR/zeno-instr" test "$ROOT/compiler/engine" "${JOBS_ARGS[@]}" --cache-dir "$WORK_DIR/train-test-cache"
ZENO_RUNTIME_DIR="$RUNTIME_DIR" \
    "$WORK_DIR/zeno-instr" build "$ROOT/apps/cli" --release --emit=ir-manifest "${JOBS_ARGS[@]}" --cache-dir "$WORK_DIR/train-rel-cache" -o "$WORK_DIR/train-rel.manifest"
ZENO_RUNTIME_DIR="$RUNTIME_DIR" \
    "$WORK_DIR/zeno-instr" build "$ROOT/apps/cli" "${JOBS_ARGS[@]}" --cache-dir "$WORK_DIR/train-dbg-cache" -o "$WORK_DIR/zeno-train-out"

"$PROFDATA_BIN" merge -output="$WORK_DIR/zeno.profdata" "$WORK_DIR/profraw"/*.profraw

echo "==> [PGO 3/3] Building final PGO-optimized Release compiler -> $OUT_BIN"
ZENO_RUNTIME_DIR="$RUNTIME_DIR" \
ZENO_PGO_USE="$WORK_DIR/zeno.profdata" \
    "$SEED_BIN" build "$ROOT/apps/cli" --release "${JOBS_ARGS[@]}" --cache-dir "$WORK_DIR/use-cache" -o "$OUT_BIN"

echo "PASS: PGO Release compiler built at $OUT_BIN"
