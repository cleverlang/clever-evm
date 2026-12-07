#!/usr/bin/env bash
# Proves every law of src/laws/jit_laws.clvr individually against the shipped src/jit/jit_pure.clvr,
# src/core/u256.clvr, gas.clvr and pure.clvr (copies: tools/law_pkg.py) under per-law memory and time limits.
set -uo pipefail
export PATH="$HOME/.elan/bin:$PATH"
here=$(cd "$(dirname "$0")/.." && pwd)
if [[ -z ${CLEVER_PROOF_AUDIT:-} && -f "$here/../cleverlang-preserve-none/tools/proof_audit.lean" ]]; then
  export CLEVER_PROOF_AUDIT="$here/../cleverlang-preserve-none/tools/proof_audit.lean"
fi
cd "$here"
names=("$@")
if [[ ${#names[@]} == 0 ]]; then
  names=($(grep -E '^law ' src/laws/jit_laws.clvr | sed -E 's/^law ([a-z0-9_]+).*/\1/'))
fi
fail=0
for n in "${names[@]}"; do
  d=out/jitlawrun/$n
  rm -rf "$d"
  mkdir -p "$d"
  python3 -I tools/law_pkg.py src/laws/jit_laws.clvr "$n" "$d" u256 gas pure jit_pure \
    || { echo "FAILED $n package"; fail=$((fail + 1)); continue; }
  out=$(PROVE_MAX_MB=${PROVE_MAX_MB:-3000} timeout "${LAW_TIMEOUT:-120}" tools/prove.sh "$d/jit_laws.clvr" "$d/proofs.json" 2>&1)
  code=$?
  if echo "$out" | grep -q '^proven'; then
    echo "proven $n"
  else
    why=$(echo "$out" | grep -E '^FAILED|killed|timed out|error:' | head -1 | sed -E 's/ +/ /g' | cut -c1-140)
    [[ $code == 124 ]] && why="timeout ${LAW_TIMEOUT:-120}s"
    echo "FAILED $n ${why:-exit $code}"
    fail=$((fail + 1))
  fi
done
echo "SUMMARY: $(( ${#names[@]} - fail ))/${#names[@]} proven"
exit $(( fail > 0 ? 1 : 0 ))
