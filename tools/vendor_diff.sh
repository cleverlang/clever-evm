#!/usr/bin/env bash
# The changes of the vendored crypto files (src/montfield.clv, src/weierstrass.clv, towers, bn254,
# src/safegcd.clv) against cleverlang lib/crypto at 1e23a4d5.
set -uo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
lang=${CLEVERLANG:-$here/../cleverlang}
for f in montfield weierstrass safegcd towers bn254 bls12381; do
  diff -u <(git -C "$lang" show 1e23a4d5:lib/crypto/$f.clv | sed 's/^package crypto/package evm/') \
    <(tail -n +5 "$here/src/$f.clv") --label "lib/crypto/$f.clv@1e23a4d5" --label "src/$f.clv"
done
