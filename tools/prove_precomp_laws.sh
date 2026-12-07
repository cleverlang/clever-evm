#!/usr/bin/env bash
# Proves every cryptographic precompile law of src/laws/precomp_laws.clvr against the shipped (tools/law_pkg.py)
# montfield, safegcd, towers, weierstrass, bn254, and bls12381 modules.
set -uo pipefail
export PATH="$HOME/.elan/bin:$PATH"
here=$(cd "$(dirname "$0")/.." && pwd)
if [[ -z ${CLEVER_PROOF_AUDIT:-} && -f "$here/../cleverlang-preserve-none/tools/proof_audit.lean" ]]; then
  export CLEVER_PROOF_AUDIT="$here/../cleverlang-preserve-none/tools/proof_audit.lean"
fi
cd "$here"
names=("$@")
if [[ ${#names[@]} == 0 ]]; then
  names=($(grep -E '^law ' src/laws/precomp_laws.clvr | sed -E 's/^law ([a-z0-9_]+).*/\1/'))
fi
fail=0
for n in "${names[@]}"; do
  d=out/precomplawrun/$n
  rm -rf "$d"
  mkdir -p "$d"
  python3 -I tools/law_pkg.py src/laws/precomp_laws.clvr "$n" "$d" montfield safegcd towers weierstrass bn254 bls12381 u256 secp256k1 \
    || { echo "FAILED $n package"; fail=$((fail + 1)); continue; }
  out=$(PROVE_MAX_MB=${PROVE_MAX_MB:-4096} timeout "${LAW_TIMEOUT:-180}" tools/prove.sh "$d/precomp_laws.clvr" "$d/proofs.json" 2>&1)
  code=$?
  if echo "$out" | grep -q '^proven'; then
    echo "proven $n"
  else
    why=$(echo "$out" | grep -E '^FAILED|killed|timed out|error:' | head -1 | sed -E 's/ +/ /g' | cut -c1-140)
    [[ $code == 124 ]] && why="timeout ${LAW_TIMEOUT:-180}s"
    echo "FAILED $n ${why:-exit $code}"
    fail=$((fail + 1))
  fi
done
echo "SUMMARY: $(( ${#names[@]} - fail ))/${#names[@]} proven"
exit $(( fail > 0 ? 1 : 0 ))
