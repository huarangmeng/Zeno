#!/usr/bin/env bash
set -euo pipefail

if [[ $# -lt 1 ]]; then
    echo "用法: tests/runtime/run_smoke.sh <path/to/libzeno-runtime.a>" >&2
    exit 2
fi

RUNTIME_LIB="$1"
if [[ ! -f "$RUNTIME_LIB" ]]; then
    echo "错误: 找不到运行时静态库: $RUNTIME_LIB" >&2
    exit 2
fi

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CXX="${CXX:-clang++}"
TMPDIR_ROOT="${TMPDIR:-/tmp}"
BUILD_DIR="$(mktemp -d "$TMPDIR_ROOT/zeno-runtime-smoke.XXXXXX")"
trap 'rm -rf "$BUILD_DIR"' EXIT HUP INT TERM
ulimit -c 0 2>/dev/null || true

echo "==> 检查纯 Zeno 运行时符号导出 (runtime.<mod>.<name>)"
SYMBOLS="$(nm -g --defined-only "$RUNTIME_LIB" | awk '{print $NF}' | sed 's/^_//' | sort -u)"

if printf '%s\n' "$SYMBOLS" | grep -q '^zeno_'; then
    echo "错误: 运行时静态库中残留 zeno_* 旧符号" >&2
    exit 1
fi

EXPECTED_SYMBOLS=(
    runtime.alloc.allocate
    runtime.alloc.deallocate
    runtime.alloc.reallocate
    runtime.alloc.allocatePages
    runtime.alloc.deallocatePages
    runtime.panic.abort
    runtime.panic.trap
    runtime.panic.oomAbort
    runtime.panic.oomTrap
    runtime.panic.captureStack
    runtime.thread.spawn
    runtime.thread.join
    runtime.thread.detach
    runtime.sync.mutexCreate
    runtime.sync.mutexIdentity
    runtime.sync.mutexDestroy
    runtime.sync.mutexLock
    runtime.sync.mutexTryLock
    runtime.sync.mutexUnlock
    runtime.sync.condvarCreate
    runtime.sync.condvarDestroy
    runtime.sync.condvarWait
    runtime.sync.condvarWaitTimeout
    runtime.sync.condvarSignal
    runtime.sync.condvarBroadcast
    runtime.sync.onceCreate
    runtime.sync.onceDestroy
    runtime.sync.onceCall
    runtime.sync.onceCallNoArg
    runtime.sync.atomicU64Init
    runtime.sync.atomicU64Load
    runtime.sync.atomicU64Store
    runtime.sync.atomicU64Exchange
    runtime.sync.atomicU64CompareExchange
    runtime.sync.atomicU64FetchAdd
    runtime.sync.atomicU64FetchSub
    runtime.task.runtimeCreate
    runtime.task.runtimeRelease
    runtime.task.spawn
    runtime.task.spawnBlocking
    runtime.task.spawnLocal
    runtime.task.currentScheduler
    runtime.task.wake
    runtime.task.cancel
    runtime.task.wait
    runtime.task.isCompleted
    runtime.task.registerWaiter
    runtime.task.release
    runtime.task.currentTask
    runtime.task.currentCancelled
    runtime.io.bufferFree
    runtime.io.readStdin
    runtime.io.writeStdout
    runtime.io.writeStderr
    runtime.io.fileOpen
    runtime.io.fileCreate
    runtime.io.fileRead
    runtime.io.fileWrite
    runtime.io.fileFlush
    runtime.io.fileClose
    runtime.fs.readAll
    runtime.fs.writeAll
    runtime.fs.writeAtomic
    runtime.fs.createDir
    runtime.fs.tempDir
    runtime.fs.createDirAll
    runtime.fs.removeFile
    runtime.fs.removeDirAll
    runtime.fs.rename
    runtime.fs.exists
    runtime.fs.metadata
    runtime.fs.canonicalize
    runtime.fs.readDir
    runtime.fs.dirListFree
    runtime.env.init
    runtime.env.argc
    runtime.env.argvAt
    runtime.env.getVar
    runtime.env.currentDir
    runtime.proc.exit
    runtime.proc.processId
    runtime.proc.run
    runtime.proc.resultFree
    runtime.time.monotonicNanos
    runtime.time.wallUnixSecs
)

for symbol in "${EXPECTED_SYMBOLS[@]}"; do
    if ! printf '%s\n' "$SYMBOLS" | grep -qx "$symbol"; then
        echo "错误: 运行时缺少导出符号: $symbol" >&2
        exit 1
    fi
done
echo "PASS: 纯 Zeno 运行时符号校验通过"

IS_WINDOWS=0
LINK_FLAGS=""
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) IS_WINDOWS=1 ;;
    Linux) LINK_FLAGS="-ldl" ;;
esac

if [[ "$IS_WINDOWS" -eq 1 ]]; then
    COMMON_FLAGS="-std=c++20 -UNDEBUG -Wall -Wextra -I$SCRIPT_DIR/include"
    SUITES="smoke task_sync_smoke host_os_windows_smoke"
    EXE_SUFFIX=".exe"
else
    COMMON_FLAGS="-std=c++20 -UNDEBUG -Wall -Wextra -Wpedantic -Werror -pthread -I$SCRIPT_DIR/include"
    SUITES="smoke task_sync_smoke host_os_smoke"
    EXE_SUFFIX=""
fi

for suite in $SUITES; do
    echo "==> 编译并运行运行时测试: $suite"
    "$CXX" $COMMON_FLAGS "$SCRIPT_DIR/$suite.cpp" "$RUNTIME_LIB" $LINK_FLAGS -o "$BUILD_DIR/$suite$EXE_SUFFIX"
    "$BUILD_DIR/$suite$EXE_SUFFIX"
    if [[ "$suite" == "host_os_smoke" ]]; then
        "$CXX" $COMMON_FLAGS "$SCRIPT_DIR/clock_fault_smoke.cpp" "$RUNTIME_LIB" $LINK_FLAGS -o "$BUILD_DIR/clock_fault_smoke"
        "$BUILD_DIR/clock_fault_smoke"
        "$CXX" $COMMON_FLAGS "$SCRIPT_DIR/io_fault_smoke.cpp" "$RUNTIME_LIB" $LINK_FLAGS -o "$BUILD_DIR/io_fault_smoke"
        "$BUILD_DIR/io_fault_smoke"
    fi
    echo "PASS: $suite"
done

echo "PASS: 全部纯 Zeno 运行时烟雾测试通过"
