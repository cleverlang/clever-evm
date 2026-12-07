#!/usr/bin/env bash
# Build the opt-in native drivers. For a split build, use --generate for the
# target on the compiler host, copy out/{c,jit}, then run --native on the target.
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-all}
host=$(uname -s)/$(uname -m)
target=${2:-$host}
case "$mode" in all|--generate|--native) ;; *)
  echo "usage: $0 [--generate [Darwin/arm64|Linux/x86_64] | --native]" >&2
  exit 2
esac
case "$target" in
  Darwin/arm64) backend=arm64; cpu=-mcpu=native; cc=${CC:-clang} ;;
  Linux/x86_64)
    backend=x86_64; cpu=-march=native
    if command -v clang >/dev/null 2>&1; then cc=${CC:-clang}; else cc=${CC:-gcc}; fi
    ;;
  *) echo "build_jit: unsupported target $target" >&2; exit 2 ;;
esac
if [[ $mode != --generate && $host != "$target" ]]; then
  echo "build_jit: --native must run on $target" >&2
  exit 2
fi
mkdir -p out/jit/tmp out/test out/bench
export TMPDIR="$PWD/out/jit/tmp"
if [[ $mode != --native ]]; then
  if [[ ! -s out/c/clever_evm.wide.c || ! -s out/c/clever_evm.narrow.c || ! -s out/c/clever_evm.h ]]; then
    tools/clever_c.sh out/c
  fi
  jit_compiler=${CLEVER_JIT_BIN:-${CLEVER_BIN:-$PWD/deps/clever/clever}}
  source="src/jit/jit_$backend.clvr"
  CLEVER_BIN="$jit_compiler" CLEVER_TV=strict tools/clever.sh c "$source" --require-noabort -o "out/jit/jit_$backend.c"
  CLEVER_BIN="$jit_compiler" tools/clever.sh header "$source" -o "out/jit/jit_$backend.h"
  # one dispatch per post-quantum SIMD profile, then the two joined as in out/c/clever_evm.c
  for profile in wide narrow; do
    python3 -I jit/integrate.py "out/c/clever_evm.$profile.c" "out/jit/clever_evm.$profile.c"
  done
  tools/clever_c.sh --join out/jit/clever_evm.wide.c out/jit/clever_evm.narrow.c out/jit/clever_evm.c
fi
if [[ $mode == --generate ]]; then exit 0; fi
flags=(-std=c11 -O3 "$cpu" -DCLEVER_EVM_JIT -Iout/c -Iout/jit -Ijit)
if [[ $backend == x86_64 ]]; then flags+=(-pthread); fi
if [[ ${CLEVER_JIT_PROFILE:-} == 1 ]]; then flags+=(-DCLEVER_JIT_PROFILE); fi
"$cc" "${flags[@]}" -c out/jit/clever_evm.c -o out/jit/clever_evm.o
"$cc" "${flags[@]}" -c "out/jit/jit_$backend.c" -o "out/jit/jit_$backend.o"
for source in jit_host jit_cache; do
  "$cc" "${flags[@]}" -Wall -Wextra -Werror -c "jit/$source.c" -o "out/jit/$source.o"
done
objects=(out/jit/clever_evm.o "out/jit/jit_$backend.o" out/jit/jit_host.o out/jit/jit_cache.o)
for driver in driver txdriver eestdriver; do
  "$cc" "${flags[@]}" -Wall -Werror "tests/c/$driver.c" "${objects[@]}" -o "out/test/$driver-jit"
done
"$cc" "${flags[@]}" -Wall -Werror bench/c/txbench.c "${objects[@]}" -o out/bench/txbench-jit
"$cc" "${flags[@]}" -Wall -Wextra -Werror jit/jit_test.c "${objects[@]}" -o out/test/jit_test
CLEVER_JIT_THRESHOLD=1 out/test/jit_test
echo "build_jit: ok"
