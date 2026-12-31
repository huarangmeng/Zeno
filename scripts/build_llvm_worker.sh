#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

ZENO_BIN="${ZENO_BIN:-$ROOT_DIR/out/debug/zeno}"
OUT_BIN="${OUT_BIN:-$ROOT_DIR/out/debug/zeno-llvm-worker}"
RUNTIME_DIR="${ZENO_RUNTIME_DIR:-$ROOT_DIR/out/debug}"

if [[ ! -x "$ZENO_BIN" ]]; then
  echo "error: Zeno compiler not found at $ZENO_BIN" >&2
  exit 1
fi

LLVM_CONFIG="${ZENO_LLVM_CONFIG:-}"
if [[ -z "$LLVM_CONFIG" ]]; then
  for cand in \
    /opt/homebrew/opt/llvm@23/bin/llvm-config \
    /opt/homebrew/opt/llvm/bin/llvm-config \
    /usr/local/opt/llvm@23/bin/llvm-config \
    /usr/local/opt/llvm/bin/llvm-config \
    "$(command -v llvm-config 2>/dev/null || true)"; do
    if [[ -n "$cand" && -x "$cand" ]]; then
      LLVM_CONFIG="$cand"
      break
    fi
  done
fi

if [[ -z "$LLVM_CONFIG" ]]; then
  echo "error: llvm-config not found (set ZENO_LLVM_CONFIG)" >&2
  exit 1
fi

LLVM_LIBDIR="$("$LLVM_CONFIG" --libdir)"
LLVM_VER="$("$LLVM_CONFIG" --version)"
LLVM_MAJOR="${LLVM_VER%%.*}"
LLVM_CLANG="${ZENO_LLVM_CLANG:-$("$LLVM_CONFIG" --bindir)/clang}"

LLVM_LIB_FLAG="-lLLVM"
if [[ -f "$LLVM_LIBDIR/libLLVM-${LLVM_MAJOR}.dylib" || -f "$LLVM_LIBDIR/libLLVM-${LLVM_MAJOR}.so" ]]; then
  LLVM_LIB_FLAG="-lLLVM-${LLVM_MAJOR}"
fi

BUILD_MODE_FLAGS=(--release)
DEBUG_MODE=0
for arg in "$@"; do
  case "$arg" in
    --release)
      BUILD_MODE_FLAGS=(--release)
      DEBUG_MODE=0
      ;;
    --debug)
      BUILD_MODE_FLAGS=(--debug)
      DEBUG_MODE=1
      ;;
  esac
done

echo "==> Building isolated zeno-llvm-worker (LLVM $LLVM_VER at $LLVM_LIBDIR, flags=${BUILD_MODE_FLAGS[*]})"
EXTRA_ENV=()
if [[ "$DEBUG_MODE" -eq 1 ]]; then
  EXTRA_ENV+=(ZENO_DEBUG_BACKEND=clang ZENO_DEBUG_STATIC=1)
fi
env \
  ZENO_RUNTIME_DIR="$RUNTIME_DIR" \
  ZENO_LLVM_CLANG="$LLVM_CLANG" \
  ZENO_DAEMON_NESTED=1 \
  ${EXTRA_ENV[@]+"${EXTRA_ENV[@]}"} \
  "$ZENO_BIN" build apps/llvm-worker \
  "${BUILD_MODE_FLAGS[@]}" \
  --link-arg "-L$LLVM_LIBDIR" \
  --link-arg "$LLVM_LIB_FLAG" \
  --link-arg "-Wl,-rpath,$LLVM_LIBDIR" \
  -o "$OUT_BIN"

echo "==> Probing $OUT_BIN"
"$OUT_BIN" --probe
