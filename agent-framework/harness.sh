#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")"

run() {
    printf '\n==> %s\n' "$*"
    "$@"
}

workspace_flags=(
    --workspace
    --all-targets
)

feature_packages=(
    claw-agent
    claw-api
    claw-core
    claw-persistence
    claw-context
    claw-interface
    claw-memory
    claw-permission
    claw-sandbox
    claw-skill
    claw-sys
    claw-tool
    claw-utils
)

run_package_all_features() {
    local cargo_cmd="$1"
    local package

    for package in "${feature_packages[@]}"; do
        if [[ "$cargo_cmd" == "clippy" ]]; then
            run cargo "$cargo_cmd" -p "$package" --all-targets --all-features -- -D warnings
        else
            run cargo "$cargo_cmd" -p "$package" --all-targets --all-features
        fi
    done
}

run_claw_cabi_feature_matrix() {
    local cargo_cmd="$1"
    local features

    # The two firmware logging modes deliberately compile out opposite
    # facades, so --all-features is not a valid claw-cabi shape.
    for features in "" "cache_profile rich_logging" "cache_profile prod_logging"; do
        if [[ "$cargo_cmd" == "clippy" ]]; then
            run cargo "$cargo_cmd" -p claw-cabi --all-targets \
                --no-default-features --features "$features" -- -D warnings
        else
            run cargo "$cargo_cmd" -p claw-cabi --all-targets \
                --no-default-features --features "$features"
        fi
    done
}

run cargo fmt --all --check
run python3 crates/claw-sys/tests/test_http_poll.py
run cargo clippy "${workspace_flags[@]}" -- -D warnings
run_package_all_features clippy
run_claw_cabi_feature_matrix clippy
run cargo test "${workspace_flags[@]}"
run_package_all_features test
run_claw_cabi_feature_matrix test
