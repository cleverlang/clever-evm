# cleverEVM

An Ethereum execution engine written in [CleverLang](https://github.com/cleverlang/cleverlang).
Fast, formally verified and post-quantum ready. Experimental, v0.3.0.

- **Two native JITs written in CleverLang:** ARM64 (Apple Silicon) and, new in v0.3.0,
  x86-64 (AVX-512, BMI2/ADX or baseline x86-64 paths). No LLVM, no Cranelift.
- **Apple M5 Max: 12.30× faster than revm** on Paradigm's 9 benchmark fixtures, and faster
  than the JITs: 1.56× Kingfisher, 2.06× Guillotine.
- **AMD EPYC 9B45 (Zen 5): 1.70× faster than evm2's LLVM 23 JIT** (8 of 9 fixtures) and
  1.76× Kingfisher's JIT (geomean; faster on 6 of 9). `ecrecover` is the fastest of every
  engine tested, at 18.81 µs.
- **Post-quantum at classical speed.** A token transfer signed with ML-DSA-44 runs end to end
  in 13.84 µs on the M5 Max and 15.66 µs on Zen 5. revm takes 15.20 µs and 28.42 µs for a
  classical `ecrecover` transaction on the same machines.
- **35,716 / 35,716** official Ethereum spec tests pass (Cancun + Prague) on ARM64 and on
  x86-64, on the interpreter and on the JIT.
- **200 laws formally proven.** No `unsafe`, no heap, no trap sites. Built with CleverLang
  0.2.3.

## Benchmarks

Median time per transaction over 5 interleaved rounds, with every Keccak cache off. Before
anything is timed, every engine has to agree on gas and status, and cleverEVM's output, logs
and post-state have to match revm's.

### AMD EPYC 9B45 (Zen 5), x86-64 JIT, v0.3.0

Clang 23.1.5 `-O3 -march=native`, one core pinned (CPU 3) on a quiet host.

| cleverEVM JIT vs | Geomean speedup | Faster on |
|---|---:|---:|
| revm 27.1 (interpreter) | **9.27×** | 9 of 9 |
| evm2 1.0 (TCO interpreter) | **4.20×** | 9 of 9 |
| evm2 1.0 LLVM 23 JIT | **1.70×** | 8 of 9 |
| Kingfisher JIT | **1.76×** | 6 of 9 (5 by more than 3%) |

The x86-64 JIT is slower than Kingfisher's JIT on `weth` (0.95×), `burntpix` (0.88×) and
`curve-stableswap-2pool` (0.81×), and slower than evm2's LLVM JIT on `burntpix` (0.71×).
[BENCHMARKS.md](BENCHMARKS.md) has the full table.

### Apple M5 Max, ARM64 JIT, measured at v0.2.0

| cleverEVM JIT vs | Geomean speedup | Faster on |
|---|---:|---:|
| revm 27.1 (interpreter) | **12.30×** | 9 of 9 |
| evm2 1.0 (interpreter) | **6.85×** | 9 of 9 |
| Guillotine JIT | **2.06×** | 9 of 9 |
| Kingfisher JIT | **1.56×** | 9 of 9 (8 by more than 3%) |

These rows are the v0.2.0 measurement with all 8 engines. A v0.3.0 re-check on the same
machine with revm and Kingfisher (5 rounds) gave 12.13× vs revm (9 of 9) and 1.54× vs
Kingfisher's JIT (8 of 9 by more than 3%). evm2's LLVM JIT driver is now in this repository
(`ref/evm2-nocache`, `--features llvm`).

| Fixture | revm | Kingfisher JIT | cleverEVM JIT | vs revm | vs Kingfisher |
|---|---:|---:|---:|---:|---:|
| weth | 1.67 µs | 0.50 µs | **0.39 µs** | 4.30× | 1.29× |
| fibonacci-calldata | 25.74 µs | 0.75 µs | **0.51 µs** | 50.79× | 1.48× |
| onchain-lm-v2 | 231.97 ms | 25.23 ms | **6.09 ms** | 38.07× | 4.14× |
| snailtracer | 43.05 ms | 4.24 ms | **2.87 ms** | 15.02× | 1.48× |
| burntpix | 32.74 ms | 2.87 ms | **1.97 ms** | 16.62× | 1.45× |
| erc20_transfer | 4.08 ms | 1.76 ms | **1.09 ms** | 3.74× | 1.62× |
| factorial | 27.03 µs | 0.92 µs | **0.54 µs** | 50.10× | 1.70× |
| curve-stableswap-2pool | 49.41 µs | 5.62 µs | **4.92 µs** | 10.05× | 1.14× |
| hash_10k | 1.91 ms | 1.19 ms | **1.16 ms** | 1.65× | 1.03× |

Run it yourself with `bench/sota_bench.py --chart --rounds 5`. [BENCHMARKS.md](BENCHMARKS.md)
has every engine and every number, losses included: cleverEVM's interpreter on its own is
slower than Guillotine's and Kingfisher's interpreters.

## What's inside

- **Interpreter.** Every Cancun and Prague opcode. Transaction types 0 to 4 (EIP-1559, 2930,
  4844, 3651, 3860, 7610, 7623 and 7702). Every precompile from 0x01 to 0x11, including KZG
  point evaluation and the seven BLS12-381 operations of EIP-2537. Strict RLP, the Merkle
  Patricia Trie and the state root. It ships as one C file with its header (`dist/`) and two
  Wasm builds, and it runs in buffers the host passes, with no heap.
- **Tier-2 JITs** written in CleverLang (`src/jit/`): ARM64 for Apple Silicon, and x86-64
  for Linux with AVX-512, BMI2/ADX and baseline x86-64 code paths chosen at run time. No
  LLVM, no Cranelift.
- **secp256k1 `ecrecover`** in CleverLang: 4×64-bit limbs, GLV and safegcd inversion, with no
  trap sites. 12.47 µs on `precompile-ecrecover` on the M5 Max (v0.2.0), 18.81 µs on Zen 5:
  1.40× Kingfisher and 1.51× revm there.
- **Post-quantum precompiles** at 0x12 to 0x18: ML-DSA-44, 65 and 87 verify (FIPS 204) and
  ML-KEM-768 and 1024 (FIPS 203), from clever-pq `2566f84`. With AVX-512 they run four SHAKE
  states at once (`keccakP1600x4`, 256-bit lanes), with 512-bit registers in the ML-DSA NTT.
  Elsewhere they use the narrow two- and three-way kernels. They exist only on an
  experimental fork (fork 2), never on Cancun or Prague.

## How it's checked

- **Spec tests.** execution-spec-tests v5.4.0 state tests for Cancun and Prague: 35,716 pass,
  0 fail, 0 skip, on the interpreter and on the JIT, on the Apple M5 Max (ARM64) and on the
  AMD EPYC 9B45 (x86-64) (`tests/eest.py`).
- **Differential tests** against revm 27.1.0, alloy-rlp and alloy-trie, under ASan/UBSan and
  in both Wasm builds. 20,189 / 20,189 `ecrecover` transactions match revm on the
  interpreter and on the JIT. The 9 benchmark fixtures match revm's output, gas, logs and
  post-state (`tests/chart_parity.py`).
- **Post-quantum vectors.** 202 / 202 `STATICCALL` checks of the PQ precompiles pass: ACVP
  ML-DSA sigVer and ML-KEM encap/decap vectors, plus length, gas and fork boundaries
  (`bench/pq_evm_bench.py`). They pass on the interpreter and the JIT on both machines, and
  on Zen 5 also in a build without AVX-512 (the narrow kernels).
- **Proofs.** 200 laws proven by CleverLang's kernel (bit-blasting with LRAT certificates)
  and Lean 4.34: 90 about the engine, 71 about the ARM64 JIT (encodings, gas and refund fast
  paths), 10 about the x86-64 JIT's encoders and ABI, and 29 about the precompiles (field
  inversion, curve equations, group axioms). No `sorry`, and no axiom beyond the set that
  CleverLang 0.2.3's `proof_audit.lean` allows. 9 more laws are tested but not proven
  (`src/laws/tested.clvr`).
- **Safety.** All 14 exports are proven `@noabort(strict)`. There are no trap sites in
  `src/api.clvr` (C in both PQ profiles, and Wasm), nor in either JIT (`tools/sites.py`).
  Translation validation runs in strict mode.
- **x86-64 JIT feature paths.** `jit/jit_test.c` passes on Zen 5 with AVX-512 and BMI2/ADX,
  with each disabled (`CLEVER_JIT_DISABLE_AVX512`, `CLEVER_JIT_DISABLE_BMI2_ADX`), and with
  both disabled.

## Use it

```c
#include "clever_evm.h"   // dist/clever_evm.h
// load accounts and slots into tables you allocate (clever_evm_table_init,
// clever_evm_code_init, clever_evm_account_put, clever_evm_storage_put), then
clever_evm_transact(fork, tx, 32, calldata, n, accesslist, na, auths, nau, env, ...);
clever_evm_state_root(...);   // the post-state root
clever_evm_rollback(...);     // or undo the transaction
```

`tests/c/smoke.c` is a complete example: one transaction and its state root, built against
`dist/`. Fork 0 is Cancun, fork 1 is Prague, and fork 2 is Prague plus the experimental
post-quantum precompiles. `dist/` is the portable interpreter. Its C holds both post-quantum
SIMD profiles, and the compiler keeps the wide one when AVX-512F/VL/BW/VBMI/VBMI2 are
enabled. The JIT is a separate build for Apple Silicon and Linux x86-64
(`tools/build_jit.sh`).

## Build and test

You need CleverLang 0.2.3 (tag `v0.2.3`, `a48eafac`, `deps/clever/COMMIT`). Point
`deps/clever/clever` at it, or set `CLEVER_BIN`. The v0.3.0 `dist/` was generated by the
released darwin-arm64 binary.

```
tools/fetch_fixtures.sh                  # the EEST fixtures, checked by SHA-256
tests/run.sh                             # the gate: proofs, safety, builds, differential tests, EEST, dist/
tests/run.sh --full                      # 3 seeds, larger runs, EEST under ASan/UBSan
tools/heavy.sh tools/build_jit.sh        # the JIT, its drivers and jit_test (macOS arm64, Linux x86-64)
tools/heavy.sh tools/prove_jit_laws.sh   # likewise prove_laws.sh, prove_precomp_laws.sh, prove_jit_x86_laws.sh
```

On a Linux host without the compiler, run `tools/build_jit.sh --generate Linux/x86_64` where
the compiler is, copy `out/c` and `out/jit`, then run `tools/build_jit.sh --native` on the
target.

`tests/run.sh` takes the machine lock (`tools/heavy.sh`) one part at a time, so don't wrap it
in `heavy.sh`. Bugs found in other engines while testing go only to a private disclosure
inbox, never into this repository. None have been found so far.

## Layout

A CleverLang 0.2.3 package (`clever.toml`, `package evm`), one module per directory. The
imports form one acyclic graph: core ← crypto ← precompile (← pq) ← vm ← jit. The root module
sits over vm, and `src/laws/` over everything. [docs/DESIGN.md](docs/DESIGN.md) covers the
architecture, the status codes and the buffer sizing rules.

```
src/api.clvr     the 14 exports (C ABI / Wasm)
src/core/        u256, gas, pure, optable (generated), slice
src/crypto/      keccak, secp256k1, safegcd, montfield, towers, weierstrass, bn254, bls12381
src/pq/          ML-DSA (FIPS 204), ML-KEM (FIPS 203) and their Keccak (clever-pq 2566f84)
src/precompile/  EIP-2537, EIP-4844 KZG, map-to-curve, the PQ precompiles 0x12-0x18
src/vm/          interp, tier1, state, world (transactions), precomp, rlp, mpt, root
src/jit/         the Tier-2 compilers (jit_arm64.clvr and jit_x86_64.clvr are their own entries)
src/laws/        laws, jit_laws, precomp_laws, jit_x86_laws (proven), tested (property-tested)
jit/             the C host for the JIT (code cache, W^X) and jit/integrate.py
```

## License

Apache License 2.0. See [LICENSE](LICENSE).

The benchmark programs under `deps/evmbench/` come from ipsilon/evm-benchmarks and keep their
upstream license.
