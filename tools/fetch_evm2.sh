#!/usr/bin/env bash
# Fetches evm2 (alloy-rs/evm2) at two pinned commits:
#   deps/evm2       4bd2681, the EVM2 1.0.0 interpreter and its benchmark fixtures.
#                   ref/evm2-nocache and ref/evm2/build.sh build the interpreter baselines in it.
#   deps/evm2-main  71506dc (main, 2026-12-07), for evm2's LLVM JIT (crates/jit).
#                   ref/evm2-jit-nocache builds the JIT baseline against it.
set -euo pipefail
cd "$(dirname "$0")/.."
fetch() {
  local dir=$1 pin=$2
  [[ -d $dir/.git ]] || git clone https://github.com/alloy-rs/evm2 "$dir"
  git -C "$dir" fetch --depth 1 origin "$pin" && git -C "$dir" checkout -q "$pin"
  echo "$dir at $(git -C "$dir" rev-parse --short HEAD)"
}
fetch deps/evm2 4bd268166e93c13a3965013a37e94b4c403f0da7
fetch deps/evm2-main 71506dcf7bb3d3fad2b2045365fd307fc4a59639
