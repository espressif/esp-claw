#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")"

python3 crates/claw-cabi/test_host/check_lua_abi.py
cargo check --workspace --all-targets

# Snapshots depend on rustdoc output, so they are generated with one pinned nightly.
toolchain="$(<public-api-toolchain)"
if ! cargo "+${toolchain}" public-api --version >/dev/null 2>&1; then
    echo "cargo-public-api and ${toolchain} are required. Install them with:" >&2
    echo "  rustup toolchain install ${toolchain} --profile minimal" >&2
    echo "  cargo +stable install cargo-public-api --version 0.52.0 --locked" >&2
    exit 1
fi

tmpdir="$(mktemp -d)"
trap 'rm -rf "$tmpdir"' EXIT

crates=(
    claw-agent
    claw-api
    claw-cabi
    claw-persistence
    claw-context
    claw-core
    claw-interface
    claw-log
    claw-memory
    claw-permission
    claw-sandbox
    claw-skill
    claw-sys
    claw-tool
    claw-utils
)

for crate in "${crates[@]}"; do
    snapshot="snapshots/${crate}.txt"
    current="${tmpdir}/${crate}.txt"
    echo "checking public API snapshot: ${crate}"
    cargo "+${toolchain}" public-api --manifest-path "crates/${crate}/Cargo.toml" --color never -sss >"${current}"
    diff -u "${snapshot}" "${current}"
done
