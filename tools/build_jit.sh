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
  source=src/api.clvr
  if [[ -z ${CLEVER_BIN:-} ]]; then
    # The repository-pinned compiler discovers package siblings ending in .clv.
    mkdir -p out/jit/src
    cp src/clever.toml out/jit/src/
    for file in src/*.clvr; do
      cp "$file" "out/jit/src/$(basename "${file%r}")"
    done
    source=out/jit/src/api.clv
  fi
  CLEVER_TV=strict tools/clever.sh c "$source" --require-noabort -o out/jit/strict.c >/dev/null
  tools/clever.sh header "$source" -o out/jit/strict.h
  mv out/jit/strict.c out/c/clever_evm.c
  mv out/jit/strict.h out/c/clever_evm.h
fi
python3 -I jit/integrate.py out/c/clever_evm.c out/jit/clever_evm.c
flags=(-std=c11 -O3 -mcpu=native -DCLEVER_EVM_JIT -Iout/c -Ijit)
if [[ ${CLEVER_JIT_PROFILE:-} == 1 ]]; then flags+=(-DCLEVER_JIT_PROFILE); fi
"$cc" "${flags[@]}" -c out/jit/clever_evm.c -o out/jit/clever_evm.o
"$cc" "${flags[@]}" -Wall -Wextra -Werror -c jit/arm64_jit.c -o out/jit/arm64_jit.o
objects=(out/jit/clever_evm.o out/jit/arm64_jit.o)
for driver in driver txdriver eestdriver; do
  "$cc" "${flags[@]}" -Wall -Werror "tests/c/$driver.c" "${objects[@]}" -o "out/test/$driver-jit"
done
"$cc" "${flags[@]}" -Wall -Werror bench/c/txbench.c "${objects[@]}" -o out/bench/txbench-jit
"$cc" "${flags[@]}" -Wall -Wextra -Werror jit/jit_test.c "${objects[@]}" -o out/test/jit_test
CLEVER_JIT_THRESHOLD=1 out/test/jit_test
echo "build_jit: ok"
