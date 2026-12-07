#!/usr/bin/env bash
# The changes of the vendored crypto files (src/crypto/montfield.clvr, weierstrass, towers, bn254,
# safegcd, bls12381) against cleverlang lib/crypto at 1e23a4d5. The `import self.<module>.*`
# lines of the src/ module layout are not shown.
set -uo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
lang=${CLEVERLANG:-$here/../cleverlang}
for f in montfield weierstrass safegcd towers bn254 bls12381; do
  diff -u <(git -C "$lang" show 1e23a4d5:lib/crypto/$f.clvr | sed 's/^package crypto/package evm/') \
    <(tail -n +5 "$here/src/crypto/$f.clvr" | perl -0pe 's/\n\n(?:import self\.[^\n]*\n)+/\n/') \
    --label "lib/crypto/$f.clvr@1e23a4d5" --label "src/crypto/$f.clvr"
done
