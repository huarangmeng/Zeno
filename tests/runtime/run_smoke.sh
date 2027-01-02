#!/usr/bin/env bash
set -euo pipefail

MODE="all"
SMOKES_FILTER="all"
BENCHES_FILTER="all"
usage() {
    echo "用法: tests/runtime/run_smoke.sh [--smoke-only|--bench-only] [--smokes all|none|csv] [--benches all|none|csv] <path/to/libzeno-runtime.a>" >&2
}
while [[ $# -gt 0 ]]; do
    case "$1" in
        --smoke-only) MODE="smoke"; shift ;;
        --bench-only) MODE="bench"; shift ;;
        --smokes)
            [[ $# -ge 2 ]] || { usage; exit 2; }
            SMOKES_FILTER="$2"
            shift 2
            ;;
        --smokes=*)
            SMOKES_FILTER="${1#*=}"
            shift
            ;;
        --benches)
            [[ $# -ge 2 ]] || { usage; exit 2; }
            BENCHES_FILTER="$2"
            shift 2
            ;;
        --benches=*)
            BENCHES_FILTER="${1#*=}"
            shift
            ;;
        -*)
            usage
            exit 2
            ;;
        *) break ;;
    esac
done

if [[ $# -lt 1 ]]; then
    usage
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

if [[ "$MODE" != "bench" && "$SMOKES_FILTER" != "none" ]]; then
echo "==> 检查纯 Zeno 运行时符号导出 (runtime.<mod>.<name>)"
SYMBOLS_FILE="$BUILD_DIR/symbols.txt"
nm -g --defined-only "$RUNTIME_LIB" | tr -d '\r' | awk '{print $NF}' | sed 's/^_//' | sort -u > "$SYMBOLS_FILE"

if grep -q '^zeno_' "$SYMBOLS_FILE"; then
    echo "错误: 运行时静态库中残留 zeno_* 旧符号" >&2
    exit 1
fi

EXPECTED_SYMBOLS=(
    runtime.alloc.allocate
    runtime.alloc.allocatePages
    runtime.alloc.allocateZeroed
    runtime.alloc.deallocate
    runtime.alloc.deallocatePages
    runtime.alloc.drainThreadCache
    runtime.alloc.mapMemory
    runtime.alloc.protectMemory
    runtime.alloc.reallocate
    runtime.alloc.unmapMemory
    runtime.env.argc
    runtime.env.argvAt
    runtime.env.snapshot
    runtime.env.count
    runtime.env.currentDir
    runtime.env.entry
    runtime.env.executablePath
    runtime.env.getVar
    runtime.env.init
    runtime.env.setCurrentDir
    runtime.env.setVar
    runtime.env.unsetVar
    runtime.fs.canonicalize
    runtime.fs.chmod
    runtime.fs.copyFile
    runtime.fs.createDir
    runtime.fs.createDirAll
    runtime.fs.dirListFree
    runtime.fs.exists
    runtime.fs.hardLink
    runtime.fs.metadata
    runtime.fs.readAll
    runtime.fs.readDir
    runtime.fs.readDirNames
    runtime.fs.readLink
    runtime.fs.removeDirAll
    runtime.fs.removeFile
    runtime.fs.rename
    runtime.fs.renameNoReplace
    runtime.fs.setTimes
    runtime.fs.stat
    runtime.fs.symlink
    runtime.fs.syncDir
    runtime.fs.tempDir
    runtime.fs.tempDirectory
    runtime.fs.tempFile
    runtime.fs.watchAdd
    runtime.fs.watchClose
    runtime.fs.watchCreate
    runtime.fs.watchEventFree
    runtime.fs.watchRegisterWaiter
    runtime.fs.watchRemove
    runtime.fs.watchTryNext
    runtime.fs.watchUnregisterWaiter
    runtime.fs.watchWaitNext
    runtime.fs.writeAll
    runtime.fs.writeAtomic
    runtime.io.bufferFree
    runtime.io.fileClose
    runtime.io.fileCreate
    runtime.io.fileFlush
    runtime.io.fileLock
    runtime.io.fileOpen
    runtime.io.fileOpenMode
    runtime.io.fileRead
    runtime.io.fileSeek
    runtime.io.fileSync
    runtime.io.fileTruncate
    runtime.io.fileUnlock
    runtime.io.fileWrite
    runtime.io.poll
    runtime.io.pollWithScratch
    runtime.io.readStdin
    runtime.io.writeStderr
    runtime.io.writeStdout
    runtime.net.dnsListFree
    runtime.net.metricsSnapshot
    runtime.net.resolveHost
    runtime.net.socketAccept
    runtime.net.socketBind
    runtime.net.socketCancelOp
    runtime.net.socketClose
    runtime.net.socketConnect
    runtime.net.socketCreate
    runtime.net.socketCreateUnix
    runtime.net.socketGetOption
    runtime.net.socketJoinMulticastV4
    runtime.net.socketJoinMulticastV6
    runtime.net.socketLeaveMulticastV4
    runtime.net.socketLeaveMulticastV6
    runtime.net.socketListen
    runtime.net.socketLocalAddr
    runtime.net.socketPair
    runtime.net.socketPairDgram
    runtime.net.socketPeerAddr
    runtime.net.socketPollAccept
    runtime.net.socketPollConnect
    runtime.net.socketPollRead
    runtime.net.socketPollRecvFrom
    runtime.net.socketPollSendTo
    runtime.net.socketPollUnixAccept
    runtime.net.socketPollWrite
    runtime.net.socketPollWriteVectored
    runtime.net.socketRead
    runtime.net.socketRecvBatch
    runtime.net.socketRecvFrom
    runtime.net.socketRelease
    runtime.net.socketRetain
    runtime.net.socketSendBatch
    runtime.net.socketSendFile
    runtime.net.socketSendTo
    runtime.net.socketSetKeepaliveConfig
    runtime.net.socketSetOption
    runtime.net.socketShutdown
    runtime.net.socketTakeError
    runtime.net.socketUnixAccept
    runtime.net.socketUnixBind
    runtime.net.socketUnixConnect
    runtime.net.socketUnixLocalAddr
    runtime.net.socketUnixPeerAddr
    runtime.net.socketUnixRecvFrom
    runtime.net.socketUnixSendTo
    runtime.net.socketWaitReady
    runtime.net.socketWrite
    runtime.net.socketWriteVectored
    runtime.os.availableParallelism
    runtime.os.pageSize
    runtime.os.processMemoryInfo
    runtime.os.releaseUnusedMemory
    runtime.os.shmClose
    runtime.os.shmCreate
    runtime.os.shmCreateAnonymous
    runtime.os.shmOpen
    runtime.os.shmUnlink
    runtime.panic.abort
    runtime.panic.captureStack
    runtime.panic.oomAbort
    runtime.panic.oomTrap
    runtime.panic.trap
    runtime.proc.exit
    runtime.proc.isAlive
    runtime.proc.kill
    runtime.proc.killGroup
    runtime.proc.pid
    runtime.proc.processId
    runtime.proc.abandon
    runtime.proc.release
    runtime.proc.resultFree
    runtime.proc.run
    runtime.proc.signalPid
    runtime.proc.spawn
    runtime.proc.tryWait
    runtime.proc.wait
    runtime.proc.waitTimeout
    runtime.random.fill
    runtime.random.u64
    runtime.res.bindExternalHash
    runtime.res.count
    runtime.res.entryPathAt
    runtime.res.initEmbedded
    runtime.res.initExternal
    runtime.res.lookup
    runtime.res.rootName
    runtime.res.verifyAll
    runtime.signal.raise
    runtime.signal.setDefault
    runtime.signal.setIgnore
    runtime.signal.shutdownPoll
    runtime.signal.shutdownRegisterWaiter
    runtime.signal.shutdownReset
    runtime.signal.shutdownSubscribe
    runtime.signal.shutdownUnregisterWaiter
    runtime.signal.shutdownUnsubscribe
    runtime.signal.shutdownWaitTimeout
    runtime.sync.atomicU64CompareExchange
    runtime.sync.atomicU64Exchange
    runtime.sync.atomicU64FetchAdd
    runtime.sync.atomicU64FetchSub
    runtime.sync.atomicU64Init
    runtime.sync.atomicU64Load
    runtime.sync.atomicU64Store
    runtime.sync.barrierCreate
    runtime.sync.barrierDestroy
    runtime.sync.barrierWait
    runtime.sync.condvarBroadcast
    runtime.sync.condvarCreate
    runtime.sync.condvarDestroy
    runtime.sync.condvarSignal
    runtime.sync.condvarWait
    runtime.sync.condvarWaitTimeout
    runtime.sync.mutexCreate
    runtime.sync.mutexDestroy
    runtime.sync.mutexIdentity
    runtime.sync.mutexLock
    runtime.sync.mutexTryLock
    runtime.sync.mutexUnlock
    runtime.sync.onceCall
    runtime.sync.onceCallNoArg
    runtime.sync.onceCreate
    runtime.sync.onceDestroy
    runtime.sync.rwlockCreate
    runtime.sync.rwlockDestroy
    runtime.sync.rwlockLockRead
    runtime.sync.rwlockLockWrite
    runtime.sync.rwlockTryLockRead
    runtime.sync.rwlockTryLockWrite
    runtime.sync.rwlockUnlockRead
    runtime.sync.rwlockUnlockWrite
    runtime.sync.semaphoreCreate
    runtime.sync.semaphoreDestroy
    runtime.sync.semaphorePost
    runtime.sync.semaphoreTryWait
    runtime.sync.semaphoreWait
    runtime.sync.semaphoreWaitTimeout
    runtime.task.cancel
    runtime.task.currentCancelled
    runtime.task.currentScheduler
    runtime.task.currentTask
    runtime.task.isCompleted
    runtime.task.registerWaiter
    runtime.task.release
    runtime.task.runtimeCreate
    runtime.task.runtimeCreateSingleThread
    runtime.task.runtimeCreateWithConfig
    runtime.task.runtimeRelease
    runtime.task.spawn
    runtime.task.spawnBlocking
    runtime.task.spawnLocal
    runtime.task.timerCancel
    runtime.task.timerCreate
    runtime.task.timerCreateOn
    runtime.task.timerPoll
    runtime.task.timerRelease
    runtime.task.wait
    runtime.task.wake
    runtime.thread.currentId
    runtime.thread.detach
    runtime.thread.join
    runtime.thread.spawn
    runtime.thread.tlsCreate
    runtime.thread.tlsDelete
    runtime.thread.tlsGet
    runtime.thread.tlsSet
    runtime.thread.yield
    runtime.time.localOffsetSecs
    runtime.time.monotonicNanos
    runtime.time.sleepNanos
    runtime.time.wallUnixNanos
    runtime.time.wallUnixSecs
)

for symbol in "${EXPECTED_SYMBOLS[@]}"; do
    if ! grep -Fqx "$symbol" "$SYMBOLS_FILE"; then
        echo "错误: 运行时缺少导出符号: $symbol" >&2
        exit 1
    fi
done
echo "PASS: 纯 Zeno 运行时符号校验通过"
fi

IS_WINDOWS=0
LINK_FLAGS=""
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) IS_WINDOWS=1 ;;
    Linux) LINK_FLAGS="-ldl" ;;
esac

if [[ "$IS_WINDOWS" -eq 1 ]]; then
    COMMON_FLAGS="-std=c++20 -UNDEBUG -Wall -Wextra -I$SCRIPT_DIR/include"
    LINK_FLAGS="-lshell32 -lbcrypt -lws2_32"
    ALL_SMOKE_SUITES=(smoke task_sync_smoke net_smoke host_os_windows_smoke host_extensions_smoke)
    EXE_SUFFIX=".exe"
else
    COMMON_FLAGS="-std=c++20 -UNDEBUG -Wall -Wextra -Wpedantic -Werror -pthread -I$SCRIPT_DIR/include"
    ALL_SMOKE_SUITES=(smoke task_sync_smoke net_smoke host_os_smoke clock_fault_smoke io_fault_smoke host_extensions_smoke)
    EXE_SUFFIX=""
fi
ALL_BENCH_SUITES=(task_fairness_bench poll_pipe_bench net_bench)

filter_suites() {
    local filter="$1"
    shift
    local result=()
    if [[ "$filter" == "none" || -z "$filter" ]]; then
        return 0
    fi
    if [[ "$filter" == "all" ]]; then
        for s in "$@"; do
            printf '%s\n' "$s"
        done
        return 0
    fi
    local IFS=','
    local wanted=($filter)
    for s in "$@"; do
        for w in "${wanted[@]}"; do
            if [[ "$s" == "$w" || ("$w" == "host_os_smoke" && "$s" == "host_os_windows_smoke") ]]; then
                printf '%s\n' "$s"
                break
            fi
        done
    done
}

SMOKE_SUITES=()
while IFS= read -r line; do
    [[ -n "$line" ]] && SMOKE_SUITES+=("$line")
done < <(filter_suites "$SMOKES_FILTER" "${ALL_SMOKE_SUITES[@]}")

BENCH_SUITES=()
while IFS= read -r line; do
    [[ -n "$line" ]] && BENCH_SUITES+=("$line")
done < <(filter_suites "$BENCHES_FILTER" "${ALL_BENCH_SUITES[@]}")

COMPILE_TARGETS=()
if [[ "$MODE" == "smoke" ]]; then
    COMPILE_TARGETS=(${SMOKE_SUITES[@]+"${SMOKE_SUITES[@]}"})
elif [[ "$MODE" == "bench" ]]; then
    COMPILE_TARGETS=(${BENCH_SUITES[@]+"${BENCH_SUITES[@]}"})
else
    COMPILE_TARGETS=(${SMOKE_SUITES[@]+"${SMOKE_SUITES[@]}"} ${BENCH_SUITES[@]+"${BENCH_SUITES[@]}"})
fi

if [[ "${#COMPILE_TARGETS[@]}" -eq 0 ]]; then
    echo "PASS: 纯 Zeno 运行时测试跳过（mode=$MODE smokes=$SMOKES_FILTER benches=$BENCHES_FILTER 无匹配目标）"
    exit 0
fi

echo "==> 并行编译 ${#COMPILE_TARGETS[@]} 个纯 Zeno 运行时测试目标 (mode=$MODE)"
COMPILE_PIDS=()
for target in "${COMPILE_TARGETS[@]}"; do
    "$CXX" $COMMON_FLAGS "$SCRIPT_DIR/$target.cpp" "$RUNTIME_LIB" $LINK_FLAGS -o "$BUILD_DIR/$target$EXE_SUFFIX" &
    COMPILE_PIDS+=($!)
done
COMPILE_FAIL=0
for idx in "${!COMPILE_PIDS[@]}"; do
    if ! wait "${COMPILE_PIDS[$idx]}"; then
        echo "FAIL: 编译运行时测试失败: ${COMPILE_TARGETS[$idx]}" >&2
        COMPILE_FAIL=1
    fi
done
if [[ "$COMPILE_FAIL" -ne 0 ]]; then
    exit 1
fi

if [[ ("$MODE" == "all" || "$MODE" == "smoke") && "${#SMOKE_SUITES[@]}" -gt 0 ]]; then
    echo "==> 并行运行 ${#SMOKE_SUITES[@]} 个纯 Zeno 运行时功能烟雾测试"
    SMOKE_PIDS=()
    for suite in "${SMOKE_SUITES[@]}"; do
        "$BUILD_DIR/$suite$EXE_SUFFIX" >"$BUILD_DIR/$suite.log" 2>&1 &
        SMOKE_PIDS+=($!)
    done
    SMOKE_FAIL=0
    for idx in "${!SMOKE_PIDS[@]}"; do
        suite="${SMOKE_SUITES[$idx]}"
        rc=0
        wait "${SMOKE_PIDS[$idx]}" || rc=$?
        echo "==> 运行运行时测试: $suite"
        cat "$BUILD_DIR/$suite.log"
        if [[ "$rc" -ne 0 ]]; then
            echo "FAIL: $suite (exit $rc)" >&2
            SMOKE_FAIL=1
        else
            echo "PASS: $suite"
        fi
    done
    if [[ "$SMOKE_FAIL" -ne 0 ]]; then
        exit 1
    fi
fi

if [[ ("$MODE" == "all" || "$MODE" == "bench") && "${#BENCH_SUITES[@]}" -gt 0 ]]; then
    for suite in "${BENCH_SUITES[@]}"; do
        echo "==> 串行运行运行时基准门禁: $suite"
        "$BUILD_DIR/$suite$EXE_SUFFIX"
        echo "PASS: $suite"
    done
fi

echo "PASS: 纯 Zeno 运行时测试通过 (mode=$MODE smokes=$SMOKES_FILTER benches=$BENCHES_FILTER)"
