#!/usr/bin/env bash
# The drop-in build in DIR (default dist/): clever_evm.c and clever_evm.h (`clever c
# --require-noabort`, `clever header`), clever_evm.wasm and clever_evm.direct.wasm (both Wasm
# routes), all with strict translation validation.
set -euo pipefail
cd "$(dirname "$0")/.."
export CLEVER_TV=strict
d=${1:-dist}
mkdir -p "$d"
tools/clever.sh c src/api.clvr --require-noabort -o "$d/clever_evm.c" > /dev/null
tools/clever.sh header src/api.clvr -o "$d/clever_evm.h"
tools/clever.sh wasm src/api.clvr --require-noabort -o "$d/clever_evm.wasm"
tools/clever.sh wasm src/api.clvr --direct --require-noabort -o "$d/clever_evm.direct.wasm"
echo "dist: $d"
