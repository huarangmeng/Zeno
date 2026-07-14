#!/bin/sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
CXX=${CXX:-clang++}
TMPDIR_ROOT=${TMPDIR:-/tmp}
BUILD_DIR=$(mktemp -d "$TMPDIR_ROOT/zeno-stage0-runtime.XXXXXX")
trap 'rm -rf "$BUILD_DIR"' EXIT HUP INT TERM
ulimit -c 0 2>/dev/null || true

COMMON_FLAGS="-std=c++20 -Wall -Wextra -Wpedantic -Werror"

"$CXX" $COMMON_FLAGS -ffreestanding -fno-exceptions -fno-rtti \
  -I"$ROOT" -c "$ROOT/failure_trap.cpp" -o "$BUILD_DIR/failure_trap.o"

"$CXX" $COMMON_FLAGS -pthread -I"$ROOT" \
  "$ROOT/allocator.cpp" \
  "$ROOT/failure_abort.cpp" \
  "$ROOT/failure_trap.cpp" \
  "$ROOT/thread.cpp" \
  "$ROOT/tests/smoke.cpp" \
  -o "$BUILD_DIR/runtime_smoke"

SYMBOLS=$(nm -g "$BUILD_DIR/runtime_smoke" | awk '{print $NF}' | sed 's/^_//')
for symbol in \
  zeno_stage0_allocator_allocate \
  zeno_stage0_allocator_deallocate \
  zeno_stage0_allocator_reallocate \
  zeno_stage0_panic_abort \
  zeno_stage0_panic_trap \
  zeno_stage0_oom_abort \
  zeno_stage0_oom_trap \
  zeno_stage0_thread_spawn \
  zeno_stage0_thread_join \
  zeno_stage0_thread_detach
do
  printf '%s\n' "$SYMBOLS" | grep -qx "$symbol"
done

"$BUILD_DIR/runtime_smoke"
