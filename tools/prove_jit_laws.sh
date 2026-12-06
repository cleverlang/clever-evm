#!/usr/bin/env bash
# Proves every law of src/jit_laws.clvr individually against the shipped src/jit_pure.clvr,
# src/u256.clvr, src/gas.clvr and src/pure.clvr under per-law memory and time limits.
set -uo pipefail
export PATH="$HOME/.elan/bin:$PATH"
here=$(cd "$(dirname "$0")/.." && pwd)
if [[ -z ${CLEVER_PROOF_AUDIT:-} && -f "$here/../cleverlang-preserve-none/tools/proof_audit.lean" ]]; then
  export CLEVER_PROOF_AUDIT="$here/../cleverlang-preserve-none/tools/proof_audit.lean"
fi
cd "$here"
names=("$@")
if [[ ${#names[@]} == 0 ]]; then
  names=($(grep -E '^law ' src/jit_laws.clvr | sed -E 's/^law ([a-z0-9_]+).*/\1/'))
fi
fail=0
for n in "${names[@]}"; do
  d=out/jitlawrun/$n
  rm -rf "$d"
  mkdir -p "$d"
  for f in u256 gas pure jit_pure; do ln -s "$here/src/$f.clvr" "$d/$f.clvr"; done
  printf '[package]\nname = "evm"\n' > "$d/clever.toml"
  python3 -I -c '
import re, sys
name = sys.argv[1]
s = open("src/jit_laws.clvr").read()
head = s[:s.index("\nlaw ")]
blocks = re.split(r"(?=^law )", s, flags=re.M)
body = [b for b in blocks if b.startswith(f"law {name}(")]
if not body: sys.exit(f"no law {name}")
print(head + "\n" + re.split(r"\n(?=// ====)", body[0])[0])
' "$n" > "$d/jit_laws.clvr"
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
