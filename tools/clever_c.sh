#!/usr/bin/env bash
# The C of src/api.clvr in both post-quantum SIMD profiles (src/pq/pq_simd.clvr):
#
#   tools/clever_c.sh DIR             DIR/clever_evm.{wide,narrow}.c (`clever c --require-noabort`,
#                                     strict translation validation), DIR/clever_evm.c (the two
#                                     joined) and DIR/clever_evm.h
#   tools/clever_c.sh --join W N OUT  OUT = W when the target has AVX-512F/VL/BW/VBMI/VBMI2, else N
#
# The wide profile batches four SHAKE128/256 states (keccakP1600x4, 256-bit lanes) and uses
# AVX-512 (512-bit registers in the ML-DSA NTT).
# The narrow profile is clever-pq's tuned two- and three-way path for Arm and for x86-64
# without AVX-512. The compiler picks one at preprocessing time, so each translation unit
# holds exactly one copy of every function. Both profiles are checked with the same flags.
set -euo pipefail
cd "$(dirname "$0")/.."
guard='#if defined(__x86_64__) && defined(__AVX512F__) && defined(__AVX512VL__) && defined(__AVX512BW__) && defined(__AVX512VBMI__) && defined(__AVX512VBMI2__)'
join() {
  { printf '%s\n' "$guard"; cat "$1"; printf '%s\n' '#else'; cat "$2"; printf '%s\n' '#endif'; } > "$3"
}
if [[ ${1:-} == --join ]]; then
  [[ $# == 4 ]] || { echo "usage: $0 --join WIDE NARROW OUT" >&2; exit 2; }
  join "$2" "$3" "$4"
  exit 0
fi
[[ $# == 1 ]] || { echo "usage: $0 DIR | --join WIDE NARROW OUT" >&2; exit 2; }
d=$1
mkdir -p "$d"
export CLEVER_TV=strict
# The narrow profile is the same package with PQ_WIDE_SIMD = false. tools/narrow_src.sh
# makes that copy; the C is emitted from the copy's root, so file names in it match.
work=$(tools/narrow_src.sh)
trap 'rm -rf "$work"' EXIT
tools/clever.sh c src/api.clvr --require-noabort -o "$d/clever_evm.wide.c" > /dev/null
(cd "$work" && "$OLDPWD/tools/clever.sh" c src/api.clvr --require-noabort -o "$work/narrow.c" > /dev/null)
mv "$work/narrow.c" "$d/clever_evm.narrow.c"
join "$d/clever_evm.wide.c" "$d/clever_evm.narrow.c" "$d/clever_evm.c"
tools/clever.sh header src/api.clvr -o "$d/clever_evm.h"
