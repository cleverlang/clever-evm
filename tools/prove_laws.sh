#!/usr/bin/env bash
# Proves every law of src/laws/laws.clvr on its own, in a small package of the shipped core, vm and
# crypto files it is about (tools/law_pkg.py: copies, so the laws are about the code that ships),
# each under its own memory ceiling and time limit, so one law that blows up cannot hide the
# others. Prints one line per law: `proven NAME` or `FAILED NAME reason`. Results are cached
# (out/prove-cache). Run under the host lock (tools/heavy.sh).
#   tools/prove_laws.sh [NAME...]
set -uo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
cd "$here"
names=("$@")
if [[ ${#names[@]} == 0 ]]; then
  names=($(grep -E '^law ' src/laws/laws.clvr | sed -E 's/^law ([a-z0-9_]+).*/\1/'))
fi
fail=0
for n in "${names[@]}"; do
  d=out/lawrun/$n
  rm -rf "$d"
  mkdir -p "$d"
  python3 -I tools/law_pkg.py src/laws/laws.clvr "$n" "$d" \
    u256 optable gas pure state rlp mpt keccak safegcd secp256k1 || { echo "FAILED $n package"; fail=$((fail + 1)); continue; }
  out=$(PROVE_MAX_MB=${PROVE_MAX_MB:-3000} timeout "${LAW_TIMEOUT:-300}" tools/prove.sh "$d/laws.clvr" "$d/proofs.json" 2>&1)
  code=$?
  if echo "$out" | grep -q '^proven'; then
    echo "proven $n"
  else
    why=$(echo "$out" | grep -E '^FAILED|killed|timed out' | head -1 | sed -E 's/ +/ /g' | cut -c1-140)
    [[ $code == 124 ]] && why="timeout ${LAW_TIMEOUT:-300}s"
    echo "FAILED $n ${why:-exit $code}"
    fail=$((fail + 1))
  fi
done
echo "SUMMARY: $(( ${#names[@]} - fail ))/${#names[@]} proven"
exit $(( fail > 0 ? 1 : 0 ))
