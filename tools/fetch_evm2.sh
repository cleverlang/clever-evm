#!/usr/bin/env bash
# Fetches evm2 (alloy-rs/evm2, the EVM2 1.0.0 interpreter and its benchmark fixtures) into
# deps/evm2 at the pinned commit. ref/evm2/build.sh then builds the baseline driver in it.
set -euo pipefail
cd "$(dirname "$0")/.."
PIN=4bd268166e93c13a3965013a37e94b4c403f0da7
[[ -d deps/evm2/.git ]] || git clone https://github.com/alloy-rs/evm2 deps/evm2
git -C deps/evm2 fetch --depth 1 origin "$PIN" && git -C deps/evm2 checkout -q "$PIN"
echo "evm2 at $(git -C deps/evm2 rev-parse --short HEAD)"
