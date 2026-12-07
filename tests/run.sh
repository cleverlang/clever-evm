#!/usr/bin/env bash
# The gate: everything that must hold before a commit.
#
#   tests/run.sh            the fast tier
#   tests/run.sh --full     more cases: 3 seeds of each differential suite under ASan/UBSan
#                           (150,000 single-frame programs, 60,000 transactions, 150,000 RLP
#                           items and 15,000 tries), EEST under ASan/UBSan, tested laws --n 20000
#
#  1. obligations: `clever check`; the opcode table is what tools/gen_tables.py makes; every
#     law of src/laws/laws.clvr, jit_laws.clvr, precomp_laws.clvr and jit_x86_laws.clvr proven
#     by the kernel, each alone (none failed); the tested laws of src/laws/tested.clvr pass and
#     are exactly tests/tested_laws.txt; every export
#     `@noabort(strict)` and `clever c --require-noabort` proves them; no trap site in C (both
#     post-quantum SIMD profiles) or Wasm, nor in the ARM64 and x86-64 JITs (tools/sites.py),
#     no trap call in the emitted C, no `unsafe` in src/
#  2. wasm: both builds (tools/build_wasm.sh) pass wasm-validate
#  3. differential, against revm 27.1.0 and alloy-rlp / alloy-trie: tests/difftest.py
#     (single frames), tests/txtest.py (transactions with calls, creates, full post-state),
#     tests/trietest.py (strict RLP, trie roots); at -O2, under ASan/UBSan, and the
#     transaction suite in both Wasm builds
#  4. EEST: tests/eest.py, the execution-spec-tests v5.4.0 state tests for Cancun and
#     Prague: no failure (skips are reported with their reasons)
#  5. dist/ is what tools/dist.sh makes of the sources now, and builds and runs on its own
#     with -Wall -Werror (tests/c/smoke.c)
#
# Needs clang, node, python3, cargo (offline), wabt, deps/ (tools/fetch_deps.sh,
# tools/fetch_fixtures.sh). Heavy steps take the host lock (tools/heavy.sh): never run this
# script itself under tools/heavy.sh. CLEVER_TV=strict throughout.
set -euo pipefail
cd "$(dirname "$0")/.."
export CLEVER_TV=strict
C=tools/clever.sh
OUT=out/test
mkdir -p "$OUT"
full=0; part=""
while [[ $# -gt 0 ]]; do
  case $1 in --full) full=1 ;; --part) part=$2; shift ;; *) echo "usage: tests/run.sh [--full]"; exit 2 ;; esac
  shift
done
fail() { echo "FAIL: $*"; exit 1; }
step() { echo "== $*"; }
run() { "$@" | sed 's/^/   /'; [[ ${PIPESTATUS[0]} == 0 ]] || fail "$*"; }
F=$([[ $full == 1 ]] && echo --full || true)

# ---- the parts, each run under one hold of the host lock ----
part_proofs() {
  # every law alone (tools/prove_laws.sh, prove_jit_laws.sh, prove_precomp_laws.sh,
  # prove_jit_x86_laws.sh), then the negative control must fail
  laws=0
  for k in laws jit_laws precomp_laws jit_x86_laws; do
    tools/prove_$k.sh > "$OUT/$k.log" 2>&1 || true   # the checks below name what failed
    grep '^FAILED' "$OUT/$k.log" && fail "a law of src/laws/$k.clvr is not proven"
    n=$(grep -c '^proven' "$OUT/$k.log" || true)
    [[ $n == $(grep -c '^law ' src/laws/$k.clvr) ]] || fail "$n laws proven of $(grep -c '^law ' src/laws/$k.clvr) (src/laws/$k.clvr)"
    laws=$((laws + n))
  done
  $C prove tests/neg/false_law.clvr -o "$OUT/neg.proofs.json" > "$OUT/neg.log" 2>&1 || true   # fails by design
  [[ $(grep -c '^FAILED' "$OUT/neg.log") == $(grep -c '^law ' tests/neg/false_law.clvr) ]] && ! grep -q '^proven' "$OUT/neg.log" \
    || { cat "$OUT/neg.log"; fail "a negative-control law was not rejected"; }
  tn=$([[ $full == 1 ]] && echo 20000 || echo 2000)
  $C test src/laws/tested.clvr --n $tn > "$OUT/tested.log" 2>&1 || { cat "$OUT/tested.log"; fail "a tested law fails"; }
  grep -q ", 0 failed, 0 untested" "$OUT/tested.log" || { cat "$OUT/tested.log"; fail "a tested law fails"; }
  echo "   $laws laws proven by the kernel (each alone), the $(grep -c '^law ' tests/neg/false_law.clvr) negative controls (simp, bv, decide, lean) rejected; $(grep -c . tests/tested_laws.txt) tested (--n $tn)"
}
part_build() {
  for t in c wasm; do
    s=$(python3 -I tools/sites.py src/api.clvr --target $t 2>&1)
    [[ $s == 'no trap sites' ]] || { echo "$s"; fail "trap sites left ($t)"; }
  done
  narrow=$(tools/narrow_src.sh)
  s=$(python3 -I tools/sites.py "$narrow/src/api.clvr" --target c 2>&1)
  rm -rf "$narrow"
  [[ $s == 'no trap sites' ]] || { echo "$s"; fail "trap sites left (c, narrow PQ SIMD profile)"; }
  for e in src/jit/jit_arm64.clvr src/jit/jit_x86_64.clvr src/jit/jit_cfg.clvr; do
    s=$(python3 -I tools/sites.py $e 2>&1)
    [[ $s == 'no trap sites' ]] || { echo "$s"; fail "trap sites left ($e)"; }
  done
  tools/build_test.sh > "$OUT/build.log" 2>&1 || { cat "$OUT/build.log"; fail "build (clever c --require-noabort, drivers, oracles)"; }
  tools/build_wasm.sh > "$OUT/wasm.log" 2>&1 || { cat "$OUT/wasm.log"; fail "wasm build"; }
  sed 's/^/   /' "$OUT/wasm.log"
  tools/build_rv32.sh > "$OUT/rv32.log" 2>&1 || { cat "$OUT/rv32.log"; fail "rv32 build"; }
  run tools/run_rv32.sh
  echo "   $(grep -c '^export fun' src/api.clvr) exports @noabort(strict), proven (--require-noabort); no trap site (C wide and narrow, Wasm, both JITs)"
}
part_diff() {
  if [[ $full == 1 ]]; then seeds="1 2 3"; nd=50000; nt=20000; np=10000; nr=50000; else seeds=1; nd=20000; nt=5000; np=3000; nr=20000; fi
  for seed in $seeds; do
    for v in "" -san; do
      run python3 -I tests/difftest.py --n $nd --seed $seed --driver out/test/driver$v
      run python3 -I tests/txtest.py --n $nt --seed $seed --driver out/test/txdriver$v
      run python3 -I tests/txtest.py --n $np --seed $seed --fork prague --driver out/test/txdriver$v
      run python3 -I tests/trietest.py --n $nr --seed $seed --driver out/test/trie$v
    done
    # several transactions on one state; each transaction run, rolled back and run again
    run python3 -I tests/txtest.py --n $np --seed $seed --multi 3 --driver out/test/txdriver
    CLEVER_TX_ROLLBACK=1 run python3 -I tests/txtest.py --n $np --seed $seed --fork prague --multi 2 --driver out/test/txdriver-san
    for w in out/wasm/clever_evm.wasm out/wasm/clever_evm.direct.wasm; do
      run python3 -I tests/txtest.py --n $nt --seed $seed --driver $w
      run python3 -I tests/txtest.py --n $np --seed $seed --fork prague --multi 2 --driver $w
    done
  done
}
part_eest() {
  run python3 -I tests/eest.py --fails "$OUT/eest_fails.txt" --json "$OUT/eest.json"
  if [[ $full == 1 ]]; then run python3 -I tests/eest.py --driver out/test/eestdriver-san --fails "$OUT/eest_san_fails.txt"; fi
  tools/dist.sh "$OUT/dist" > /dev/null
  for f in clever_evm.c clever_evm.h clever_evm.wasm clever_evm.direct.wasm; do
    cmp -s "$OUT/dist/$f" "dist/$f" || fail "dist/$f differs from what the sources and this compiler give: run tools/dist.sh"
  done
  clang -std=c11 -O2 -Wall -Werror -Idist tests/c/smoke.c dist/clever_evm.c -o "$OUT/smoke" 2> "$OUT/smoke-cc.log" \
    || { cat "$OUT/smoke-cc.log"; fail "dist/clever_evm.c does not build cleanly with tests/c/smoke.c"; }
  run "$OUT/smoke"
}
if [[ -n $part ]]; then "part_$part"; exit 0; fi

[[ -n ${CLEVER_BIN:-} || -x deps/clever/clever ]] || fail "no compiler: link deps/clever/clever or set CLEVER_BIN"
[[ -d deps/fixtures/v5.4.0/fixtures/state_tests ]] || fail "deps/fixtures is missing: run tools/fetch_fixtures.sh"
step "obligations"
$C check src/api.clvr > /dev/null
python3 -I tools/gen_tables.py --check > "$OUT/tables.log" || { cat "$OUT/tables.log"; fail "src/core/optable.clvr is stale"; }
grep -E '^law' src/laws/tested.clvr | sed -E 's/^law ([a-z0-9_]+).*/\1/' | diff -u tests/tested_laws.txt - || fail "tests/tested_laws.txt is not the laws of src/laws/tested.clvr"
[[ $(grep -c '^@noabort(strict)$' src/api.clvr) == $(grep -c '^export fun' src/api.clvr) ]] || fail "an export is not @noabort(strict)"
if grep -rnE --include='*.clvr' '\bunsafe\b' src | grep -vE '^[^:]+:[0-9]+:\s*//'; then fail "unsafe in src/"; fi
tools/heavy.sh tests/run.sh --part proofs $F || exit 1
step "build, trap sites, wasm"
tools/heavy.sh tests/run.sh --part build $F || exit 1
[[ $(grep -v '^ \*' out/c/clever_evm.c | grep -c '__builtin_trap()' || true) == 0 ]] || fail "a trap call in the emitted C"
step "differential (revm 27.1.0, alloy-rlp, alloy-trie; -O2, ASan/UBSan, both Wasm builds)"
tools/heavy.sh tests/run.sh --part diff $F || exit 1
step "EEST state tests, dist/"
tools/heavy.sh tests/run.sh --part eest $F || exit 1
echo "== ok"
