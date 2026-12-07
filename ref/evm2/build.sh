#!/usr/bin/env bash
# Builds evm2ref inside evm2's workspace (deps/evm2: its Cargo.lock, its `bench` profile, native CPU).
#   ref/evm2/build.sh [stable|nightly]   -> ref/evm2/evm2ref-<toolchain>
# On stable evm2's build script selects the `match` dispatch backend; on nightly, `tco` (tail calls).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); tc=${1:-stable}
cd "$here/../../deps/evm2"
mkdir -p crates/cli/examples && cp "$here/evm2ref.rs" crates/cli/examples/evm2ref.rs
RUSTFLAGS="-C target-cpu=native" CARGO_TARGET_DIR="target-$tc" cargo "+$tc" build --profile bench -p evm2-cli --example evm2ref
cp "target-$tc/release/examples/evm2ref" "$here/evm2ref-$tc"
