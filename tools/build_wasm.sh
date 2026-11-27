#!/usr/bin/env bash
# The two Wasm builds, with strict translation validation, each checked by wasm-validate:
#   out/wasm/clever_evm.wasm         `clever wasm` (the LLVM route)
#   out/wasm/clever_evm.direct.wasm  `clever wasm --direct` (Clever's verified emitter)
set -euo pipefail
cd "$(dirname "$0")/.."
export CLEVER_TV=strict
mkdir -p out/wasm
tools/clever.sh wasm src/api.clvr --require-noabort -o out/wasm/clever_evm.wasm
tools/clever.sh wasm src/api.clvr --direct --require-noabort -o out/wasm/clever_evm.direct.wasm
for w in out/wasm/clever_evm.wasm out/wasm/clever_evm.direct.wasm; do
  wasm-validate --enable-all "$w"
  echo "$w: $(wc -c < "$w" | tr -d ' ') bytes, valid"
done
