#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")"

# Snapshots depend on rustdoc output, so they are generated with one pinned nightly.
toolchain="$(<public-api-toolchain)"
if ! cargo "+${toolchain}" public-api --version >/dev/null 2>&1; then
    echo "cargo-public-api and ${toolchain} are required. Install them with:" >&2
    echo "  rustup toolchain install ${toolchain} --profile minimal" >&2
    echo "  cargo +stable install cargo-public-api --version 0.52.0 --locked" >&2
    exit 1
fi

mkdir -p snapshots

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
    echo "updating public API snapshot: ${crate}"
    cargo "+${toolchain}" public-api --manifest-path "crates/${crate}/Cargo.toml" --color never -sss \
        >"snapshots/${crate}.txt"
done
