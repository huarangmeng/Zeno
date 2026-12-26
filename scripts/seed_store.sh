#!/usr/bin/env bash
# Clean checkouts use the same SDK release as CI. Explicit --seed still wins.
fetch_release_seed() {
    python3 "$1/scripts/fetch_sdk_seed.py" "$1/out/seed-bootstrap"
}

# A pre-unit seed rejects development tables even when compiling production
# code. Only stage zero gets a private production view; later stages always
# use the original manifests. Do not hide any other manifest diagnostics.
prepare_seed_sources() {
    local seed="$1" probe
    SEED_PROD_BIN="$seed"
    SEED_PROD_COMPILER="$COMPILER_ARG"
    SEED_PROD_RUNTIME="$RUNTIME_ARG"
    SEED_PROD_CLI="packages/cli"
    if probe=$("$seed" manifest-check "$ROOT/lib/zeno/alloc/Zeno.toml" 2>&1); then
        return 0
    fi
    if [[ "$probe" != *"unknown manifest section 'tests.dependencies'"* &&
          "$probe" != *"unknown manifest section 'benchmark.dependencies'"* ]]; then
        echo "$probe" >&2
        return 1
    fi
    SEED_VIEW=$(mktemp -d "${TMPDIR:-/tmp}/zeno-seed-src.XXXXXXXX")
    trap 'rm -rf "$SEED_VIEW"' EXIT
    "$PYTHON_BIN" "$SCRIPT_DIR/seed_production_view.py" "$ROOT" "$seed" "$COMPILER_ARG" "$RUNTIME_ARG" "$SEED_VIEW"
    SEED_PROD_BIN="$SEED_VIEW/bin/zeno"
    SEED_PROD_COMPILER="$SEED_VIEW/compiler"
    SEED_PROD_RUNTIME="$SEED_VIEW/lib/zeno/runtime"
    SEED_PROD_CLI="$SEED_VIEW/packages/cli"
}
