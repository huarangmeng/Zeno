#!/usr/bin/env bash
# Unified POSIX (Linux/macOS) CI execution entrypoint driven by `scripts/classify_changes.py` outputs.
# Expects CHG_* environment variables (from `changes` job outputs) and `--seed <dir>`.
set -euo pipefail

SEED_DIR="out/ci-seed"
while [[ $# -gt 0 ]]; do
    case "$1" in
        --seed) SEED_DIR="$2"; shift 2 ;;
        --seed=*) SEED_DIR="${1#*=}"; shift ;;
        *) echo "usage: scripts/ci_run_platform.sh [--seed DIR]" >&2; exit 2 ;;
    esac
done

chmod +x scripts/verify_bootstrap.sh tests/runtime/run_smoke.sh tests/ffi/run_smoke.sh

BUILD_TOOLCHAIN="${CHG_BUILD_TOOLCHAIN:-true}"
RUNTIME_SMOKES="${CHG_RUNTIME_SMOKES:-all}"
CHECK_BENCHMARKS="${CHG_CHECK_BENCHMARKS:-none}"
FFI_SMOKE="${CHG_FFI_SMOKE:-true}"
COMPILER_TESTS="${CHG_COMPILER_TESTS:-true}"
PIPELINE="${CHG_PIPELINE:-true}"
CROSS_OS="${CHG_CROSS_OS:-all}"
SPEC_MODE="${CHG_SPEC_MODE:-full}"
SPEC_CATEGORIES="${CHG_SPEC_CATEGORIES:-}"
PACKAGE_TARGETS="${CHG_PACKAGE_TARGETS:-}"
SPEC_EXAMPLES="${CHG_SPEC_EXAMPLES:-true}"

SEED_BIN="$SEED_DIR/bin/zeno"
if [[ ! -x "$SEED_BIN" ]]; then
    echo "error: layout-3 SDK seed missing executable bin/zeno: $SEED_BIN" >&2
    exit 2
fi
SEED_RT_DIR=""
for cand_rt in "$SEED_DIR"/targets/*/runtime; do
    if [[ -f "$cand_rt/libzeno-runtime.a" ]]; then
        SEED_RT_DIR="$cand_rt"
        break
    fi
done
if [[ -z "$SEED_RT_DIR" ]]; then
    echo "error: layout-3 SDK seed missing targets/*/runtime/libzeno-runtime.a under $SEED_DIR" >&2
    exit 2
fi

if [[ "$BUILD_TOOLCHAIN" == "true" ]]; then
    BOOT_ARGS=(
        --release
        --single-generation
        --seed "$SEED_BIN"
        --seed-runtime-dir "$SEED_RT_DIR"
        --runtime-smokes "$RUNTIME_SMOKES"
        --runtime-benches none
        --zeno-benches none
        --check-benchmarks "$CHECK_BENCHMARKS"
        --cross-os "$CROSS_OS"
    )
    if [[ "$FFI_SMOKE" != "true" ]]; then BOOT_ARGS+=(--skip-ffi); fi
    if [[ "$COMPILER_TESTS" != "true" ]]; then BOOT_ARGS+=(--skip-compiler-test); fi
    if [[ "$PIPELINE" != "true" ]]; then BOOT_ARGS+=(--skip-pipeline); fi
    if [[ "$SPEC_MODE" == "none" ]]; then
        BOOT_ARGS+=(--skip-spec)
    elif [[ "$SPEC_MODE" == "filtered" ]]; then
        if [[ -n "$SPEC_CATEGORIES" ]]; then BOOT_ARGS+=(--spec-categories "$SPEC_CATEGORIES"); fi
        if [[ -n "$PACKAGE_TARGETS" ]]; then BOOT_ARGS+=(--spec-packages "$PACKAGE_TARGETS"); fi
        if [[ "$SPEC_EXAMPLES" != "true" ]]; then BOOT_ARGS+=(--spec-no-examples); fi
    fi
    scripts/verify_bootstrap.sh "${BOOT_ARGS[@]}"
    if [[ -n "${ZENO_CI_CACHE_DIR:-}" && -x out/bootstrap/zeno ]]; then
        for sub in cli2 compiler-test; do
            if [[ -d "$ZENO_CI_CACHE_DIR/$sub" ]]; then
                out/bootstrap/zeno cache prune --scope all --max-mb 512 --cache-dir "$ZENO_CI_CACHE_DIR/$sub" >/dev/null 2>&1 || true
            fi
        done
    fi
    exit 0
fi

echo "==> Production sources unchanged: reusing verified seed ($SEED_DIR) for scoped checks"
export ZENO_RUNTIME_DIR="$(cd "$SEED_RT_DIR" && pwd)"
if [[ "$RUNTIME_SMOKES" != "none" ]]; then
    bash tests/runtime/run_smoke.sh --smoke-only --smokes "$RUNTIME_SMOKES" "$SEED_RT_DIR/libzeno-runtime.a"
fi
if [[ "$FFI_SMOKE" == "true" ]]; then
    bash tests/ffi/run_smoke.sh "$SEED_BIN" "$SEED_RT_DIR/libzeno-runtime.a"
fi
if [[ "$CHECK_BENCHMARKS" != "none" && -n "$CHECK_BENCHMARKS" ]]; then
    IFS=',' read -r -a BENCH_PKGS <<<"$CHECK_BENCHMARKS"
    for bpkg in "${BENCH_PKGS[@]}"; do
        [[ -n "$bpkg" ]] || continue
        echo "  -> zeno check $bpkg --benchmark"
        "$SEED_BIN" check "$bpkg" --benchmark
    done
fi
if [[ "$SPEC_MODE" != "none" ]]; then
    SPEC_ARGS=(--compiler "$SEED_BIN")
    if [[ "$SPEC_MODE" == "filtered" ]]; then
        if [[ -n "$SPEC_CATEGORIES" ]]; then SPEC_ARGS+=(--category "$SPEC_CATEGORIES"); fi
        if [[ -n "$PACKAGE_TARGETS" ]]; then SPEC_ARGS+=(--packages "$PACKAGE_TARGETS"); fi
        if [[ "$SPEC_EXAMPLES" != "true" ]]; then SPEC_ARGS+=(--no-examples); fi
    fi
    python3 scripts/run_spec_tests.py "${SPEC_ARGS[@]}"
fi
