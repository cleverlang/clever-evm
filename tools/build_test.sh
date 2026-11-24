#!/usr/bin/env bash
# Builds the C of src/ (clever c --require-noabort, strict translation validation) and every
# test driver twice: -O2, and -O1 under ASan + UBSan (out/test/*-san). Then the oracles
# (ref/revm, ref/trie: cargo --offline --release, target-cpu=native) and the benchmark
# driver (-O3). Run under the host lock (tools/heavy.sh).
set -euo pipefail
cd "$(dirname "$0")/.."
export CLEVER_TV=strict
mkdir -p out/c out/test out/bench
tools/clever.sh c src/api.clv --require-noabort -o out/c/clever_evm.c > /dev/null
tools/clever.sh header src/api.clv -o out/c/clever_evm.h
CC=${CC:-clang}
SAN="-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer"
$CC -std=c11 -O2 -mcpu=native -c out/c/clever_evm.c -o out/test/clever_evm.o
$CC -std=c11 -O1 $SAN -c out/c/clever_evm.c -o out/test/clever_evm-san.o
for d in driver txdriver trie eestdriver; do
  $CC -std=c11 -O2 -mcpu=native -Wall -Werror -Iout/c tests/c/$d.c out/test/clever_evm.o -o out/test/$d
  $CC -std=c11 -O1 $SAN -Wall -Werror -Iout/c tests/c/$d.c out/test/clever_evm-san.o -o out/test/$d-san
done
$CC -std=c11 -O3 -mcpu=native -Wall -Werror -Iout/c bench/c/bench.c out/c/clever_evm.c -o out/bench/bench
(cd ref/revm && cargo build --offline --release -q)
(cd ref/trie && cargo build --offline --release -q)
echo "build: ok"
