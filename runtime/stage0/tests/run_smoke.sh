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

"$CXX" $COMMON_FLAGS -pthread -I"$ROOT" \
  "$ROOT/allocator.cpp" \
  "$ROOT/host_os.cpp" \
  "$ROOT/tests/host_os_smoke.cpp" \
  -o "$BUILD_DIR/host_os_smoke"

SYMBOLS=$(
  {
    nm -g "$BUILD_DIR/runtime_smoke"
    nm -g "$BUILD_DIR/host_os_smoke"
  } | awk '{print $NF}' | sed 's/^_//'
)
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
  zeno_stage0_thread_detach \
  zeno_stage0_host_buffer_free \
  zeno_stage0_io_write_stdout \
  zeno_stage0_io_write_stderr \
  zeno_stage0_io_file_open \
  zeno_stage0_io_file_create \
  zeno_stage0_io_file_read \
  zeno_stage0_io_file_write \
  zeno_stage0_io_file_flush \
  zeno_stage0_io_file_close \
  zeno_stage0_fs_read_all \
  zeno_stage0_fs_write_all \
  zeno_stage0_fs_write_atomic \
  zeno_stage0_fs_create_dir_all \
  zeno_stage0_fs_remove_file \
  zeno_stage0_fs_remove_dir_all \
  zeno_stage0_fs_rename \
  zeno_stage0_fs_exists \
  zeno_stage0_fs_metadata \
  zeno_stage0_fs_canonicalize \
  zeno_stage0_fs_read_dir \
  zeno_stage0_fs_dir_list_free \
  zeno_stage0_env_init \
  zeno_stage0_env_argc \
  zeno_stage0_env_argv_at \
  zeno_stage0_env_get_var \
  zeno_stage0_env_current_dir \
  zeno_stage0_proc_exit \
  zeno_stage0_proc_run \
  zeno_stage0_proc_result_free \
  zeno_stage0_time_monotonic_nanos \
  zeno_stage0_time_wall_unix_secs
do
  printf '%s\n' "$SYMBOLS" | grep -qx "$symbol"
done

"$BUILD_DIR/runtime_smoke"
"$BUILD_DIR/host_os_smoke"
