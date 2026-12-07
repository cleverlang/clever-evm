#!/usr/bin/env bash
# Build the opt-in native drivers. Run with tools/heavy.sh tools/build_jit.sh.
set -euo pipefail
cd "$(dirname "$0")/.."
[[ $(uname -s)/$(uname -m) == Darwin/arm64 ]] || {
  echo "build_jit: Apple Silicon macOS is required" >&2
  exit 2
}
cc=${CC:-clang}
mkdir -p out/jit/tmp out/test out/bench
export TMPDIR="$PWD/out/jit/tmp"
if [[ ! -s out/c/clever_evm.c || ! -s out/c/clever_evm.h ]]; then
  mkdir -p out/c
  CLEVER_TV=strict tools/clever.sh c src/api.clvr --require-noabort -o out/jit/strict.c >/dev/null
  tools/clever.sh header src/api.clvr -o out/jit/strict.h
  mv out/jit/strict.c out/c/clever_evm.c
  mv out/jit/strict.h out/c/clever_evm.h
fi
# The JIT compiler is its own entry (module `jit`), built by the same compiler unless
# CLEVER_JIT_BIN names another.
jit_compiler=${CLEVER_JIT_BIN:-${CLEVER_BIN:-$PWD/deps/clever/clever}}
CLEVER_BIN="$jit_compiler" CLEVER_TV=strict tools/clever.sh c src/jit/jit_arm64.clvr --require-noabort -o out/jit/jit_arm64.c
CLEVER_BIN="$jit_compiler" tools/clever.sh header src/jit/jit_arm64.clvr -o out/jit/jit_arm64.h
python3 -I jit/integrate.py out/c/clever_evm.c out/jit/clever_evm.c
flags=(-std=c11 -O3 -mcpu=native -DCLEVER_EVM_JIT -Iout/c -Iout/jit -Ijit)
if [[ ${CLEVER_JIT_PROFILE:-} == 1 ]]; then flags+=(-DCLEVER_JIT_PROFILE); fi
"$cc" "${flags[@]}" -c out/jit/clever_evm.c -o out/jit/clever_evm.o
"$cc" "${flags[@]}" -c out/jit/jit_arm64.c -o out/jit/jit_arm64.o
for source in jit_host jit_cache; do
  "$cc" "${flags[@]}" -Wall -Wextra -Werror -c "jit/$source.c" -o "out/jit/$source.o"
done
objects=(out/jit/clever_evm.o out/jit/jit_arm64.o out/jit/jit_host.o out/jit/jit_cache.o)
for driver in driver txdriver eestdriver; do
  "$cc" "${flags[@]}" -Wall -Werror "tests/c/$driver.c" "${objects[@]}" -o "out/test/$driver-jit"
done
"$cc" "${flags[@]}" -Wall -Werror bench/c/txbench.c "${objects[@]}" -o out/bench/txbench-jit
"$cc" "${flags[@]}" -Wall -Wextra -Werror jit/jit_test.c "${objects[@]}" -o out/test/jit_test
CLEVER_JIT_THRESHOLD=1 out/test/jit_test
echo "build_jit: ok"
