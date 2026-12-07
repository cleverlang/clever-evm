#!/usr/bin/env bash
# Audits each x86 encoder and ABI law against the exact functions used by the JIT.
set -euo pipefail
cd "$(dirname "$0")/.."
laws=src/laws/jit_x86_laws.clvr
if [[ $# == 0 ]]; then set -- $(sed -nE 's/^law ([a-z0-9_]+)\(.*/\1/p' "$laws"); fi
failed=0
for name in "$@"; do
  directory="out/jit-x86-laws/$name"
  python3 -I tools/law_pkg.py "$laws" "$name" "$directory" jit_x86_pure
  if output=$(PROVE_MAX_MB=${PROVE_MAX_MB:-3000} timeout "${LAW_TIMEOUT:-120}" \
      tools/prove.sh "$directory/jit_x86_laws.clvr" "$directory/proofs.json" 2>&1); then
    echo "proven $name"
  else
    echo "FAILED $name"
    echo "$output"
    failed=$((failed + 1))
  fi
done
echo "SUMMARY: $(($# - failed))/$# proven"
(( failed == 0 ))
