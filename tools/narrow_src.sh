#!/usr/bin/env bash
# Copies the package (clever.toml, src/) to a new temporary directory with the narrow
# post-quantum SIMD profile (PQ_WIDE_SIMD = false in src/pq/pq_simd.clvr) and prints its
# path. The caller removes it.
set -euo pipefail
cd "$(dirname "$0")/.."
work=$(mktemp -d)
cp -R src clever.toml "$work/"
sed 's/^const PQ_WIDE_SIMD: Bool = true$/const PQ_WIDE_SIMD: Bool = false/' \
  src/pq/pq_simd.clvr > "$work/src/pq/pq_simd.clvr"
if cmp -s src/pq/pq_simd.clvr "$work/src/pq/pq_simd.clvr"; then
  rm -rf "$work"
  echo "narrow_src: could not select the narrow SIMD profile" >&2
  exit 1
fi
echo "$work"
