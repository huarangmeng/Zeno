#!/usr/bin/env bash
# Clean checkouts use the same SDK release as CI. Explicit --seed still wins.
fetch_release_seed() {
    python3 "$1/scripts/fetch_sdk_seed.py" "$1/out/seed-bootstrap"
}
