#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 2 ]]; then
    echo "用法: bash tests/ffi/run_smoke.sh <zeno> <libzeno-runtime.a>" >&2
    exit 2
fi

COMPILER="$1"
RUNTIME_LIB="$2"
CLANG_BIN="${ZENO_LLVM_CLANG:-clang}"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
mkdir -p "$ROOT/out"
BUILD_DIR="$(mktemp -d "$ROOT/out/c-ffi-smoke.XXXXXX")"
trap 'rm -rf "$BUILD_DIR"' EXIT

LINK_FLAGS=()
CFLAGS=()
if [[ "$(uname -s)" == Linux ]]; then
    LINK_FLAGS+=(-ldl -pthread -lm)
elif [[ "$(uname -s)" == Darwin ]]; then
    SDK_PATH="${SDKROOT:-}"
    if [[ -z "$SDK_PATH" ]] && command -v xcrun >/dev/null 2>&1; then
        SDK_PATH="$(xcrun --show-sdk-path 2>/dev/null || true)"
    fi
    if [[ -n "$SDK_PATH" ]]; then
        CFLAGS+=(-isysroot "$SDK_PATH")
    fi
fi
ZENO_LLVM_CLANG="$CLANG_BIN" ZENO_RUNTIME_DIR="$(dirname "$RUNTIME_LIB")" "$COMPILER" build "$SCRIPT_DIR" --emit obj \
    --cache-dir "$BUILD_DIR/cache" -o "$BUILD_DIR/api.o"
"$CLANG_BIN" -std=c11 -O2 ${CFLAGS[@]+"${CFLAGS[@]}"} "$SCRIPT_DIR/caller.c" "$BUILD_DIR/api.o" "$RUNTIME_LIB" \
    ${LINK_FLAGS[@]+"${LINK_FLAGS[@]}"} -o "$BUILD_DIR/test.exe"
(cd "$BUILD_DIR" && ./test.exe)
echo "PASS: C ABI pointer and integer round trips"
