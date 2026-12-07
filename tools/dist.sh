#!/usr/bin/env bash
# The drop-in build in DIR (default dist/): clever_evm.c and clever_evm.h (`clever c
# --require-noabort` of both post-quantum SIMD profiles, joined by tools/clever_c.sh, and
# `clever header`), clever_evm.wasm and clever_evm.direct.wasm (both Wasm routes, the wide
# profile), all with strict translation validation.
set -euo pipefail
cd "$(dirname "$0")/.."
export CLEVER_TV=strict
d=${1:-dist}
mkdir -p "$d"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
tools/clever_c.sh "$work"
cp "$work/clever_evm.c" "$work/clever_evm.h" "$d/"
tools/clever.sh wasm src/api.clvr --require-noabort -o "$d/clever_evm.wasm"
tools/clever.sh wasm src/api.clvr --direct --require-noabort -o "$d/clever_evm.direct.wasm"
echo "dist: $d"
