#!/usr/bin/env bash
# Runs the pinned Clever compiler, deps/clever/clever (tools/pin_compiler.sh copies it from
# the feat-zstd-noabort cleverlang worktree, whose lookup16 / maskBits / compressLanes
# lower to Wasm SIMD128), or $CLEVER_BIN if set.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
export PATH="$HOME/.elan/bin:$PATH"
# `proof by lean:` proofs are audited (allowed axioms) by the toolchain's audit file
export CLEVER_PROOF_AUDIT="${CLEVER_PROOF_AUDIT:-$here/../cleverlang/tools/proof_audit.lean}"
bin=${CLEVER_BIN:-$here/deps/clever/clever}
[[ -x $bin ]] || { echo "tools/clever.sh: no compiler at $bin (run tools/pin_compiler.sh)" >&2; exit 2; }
exec "$bin" "$@"
