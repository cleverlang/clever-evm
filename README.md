# cleverEVM

An Ethereum execution engine written in [CleverLang](https://github.com/cleverlang/cleverlang).
Fast, formally verified and post-quantum ready. Experimental, v0.2.0.

- **12.30× faster than revm** on Paradigm's 9 benchmark fixtures, and faster than the JITs:
  1.56× Kingfisher, 2.06× Guillotine.
- **Post-quantum at classical speed.** A token transfer signed with ML-DSA-44 runs end to end
  in 13.87 µs. revm takes 14.83 µs for a classical `ecrecover` transaction.
- **35,716 / 35,716** official Ethereum spec tests pass (Cancun + Prague).
- **190 laws formally proven.** No `unsafe`, no heap, no trap sites.

## Benchmarks

Median time per transaction on an Apple M5 Max, over 5 interleaved rounds, with every Keccak
cache off. Before anything is timed, every engine has to agree on gas and status, and
cleverEVM's output, logs and post-state have to match revm's.

| cleverEVM JIT vs | Geomean speedup | Faster on |
|---|---:|---:|
| revm 27.1 (interpreter) | **12.30×** | 9 of 9 |
| evm2 1.0 (interpreter) | **6.85×** | 9 of 9 |
| Guillotine JIT | **2.06×** | 9 of 9 |
| Kingfisher JIT | **1.56×** | 9 of 9 |

evm2's LLVM JIT was timed in a later run of the same harness, where cleverEVM was 2.33×
faster. That driver is not in this repository yet.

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
- **ARM64 Tier-2 JIT** for Apple Silicon (`src/jit/`), written in CleverLang. No LLVM, no
  Cranelift.
- **secp256k1 `ecrecover`** in CleverLang: 4×64-bit limbs, GLV and safegcd inversion, with no
  trap sites. 12.47 µs on `precompile-ecrecover`.
- **Post-quantum precompiles** at 0x12 to 0x18: ML-DSA-44, 65 and 87 verify (FIPS 204) and
  ML-KEM-768 and 1024 (FIPS 203). They exist only on an experimental fork (fork 2), never on
  Cancun or Prague.

## How it's checked

- **Spec tests.** execution-spec-tests v5.4.0 state tests for Cancun and Prague: 35,716 pass,
  0 fail, 0 skip, on the interpreter and on the JIT (`tests/eest.py`).
- **Differential tests** against revm 27.1.0, alloy-rlp and alloy-trie, under ASan/UBSan and
  in both Wasm builds. 20,189 / 20,189 `ecrecover` transactions match revm on the
  interpreter and on the JIT. The 9 benchmark fixtures match revm's output, gas, logs and
  post-state (`tests/chart_parity.py`).
- **Post-quantum vectors.** 202 / 202 `STATICCALL` checks of the PQ precompiles pass: ACVP
  ML-DSA sigVer and ML-KEM encap/decap vectors, plus length, gas and fork boundaries
  (`bench/pq_evm_bench.py`).
- **Proofs.** 190 laws proven by CleverLang's kernel (bit-blasting with LRAT certificates)
  and Lean 4.34: 90 about the engine, 71 about the JIT (encodings, gas and refund fast paths)
  and 29 about the precompiles (field inversion, curve equations, group axioms). No `sorry`,
  and no axiom beyond the set that cleverlang's `tools/proof_audit.lean` allows. 9 more laws
  are tested but not proven (`src/laws/tested.clvr`).
- **Safety.** All 14 exports are proven `@noabort(strict)`. There are no trap sites in
  `src/api.clvr` or in the JIT (`tools/sites.py`), and translation validation runs in strict
  mode.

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
post-quantum precompiles. `dist/` is the portable interpreter. The JIT is a separate build
for Apple Silicon (`tools/build_jit.sh`).

## Build and test

You need the CleverLang compiler at `a28cb5ee` (0.2.1, `deps/clever/COMMIT`). Point
`deps/clever/clever` at a build of it, or set `CLEVER_BIN`.

```
tools/fetch_fixtures.sh                  # the EEST fixtures, checked by SHA-256
tests/run.sh                             # the gate: proofs, safety, builds, differential tests, EEST, dist/
tests/run.sh --full                      # 3 seeds, larger runs, EEST under ASan/UBSan
tools/heavy.sh tools/build_jit.sh        # the JIT, its drivers and jit_test (macOS arm64)
tools/heavy.sh tools/prove_jit_laws.sh   # likewise prove_laws.sh and prove_precomp_laws.sh
```

`tests/run.sh` takes the machine lock (`tools/heavy.sh`) one part at a time, so don't wrap it
in `heavy.sh`. Bugs found in other engines while testing go only to a private disclosure
inbox, never into this repository. None have been found so far.

## Layout

A CleverLang 0.2.1 package (`clever.toml`, `package evm`), one module per directory. The
imports form one acyclic graph: core ← crypto ← precompile (← pq) ← vm ← jit. The root module
sits over vm, and `src/laws/` over everything. [docs/DESIGN.md](docs/DESIGN.md) covers the
architecture, the status codes and the buffer sizing rules.

```
src/api.clvr     the 14 exports (C ABI / Wasm)
src/core/        u256, gas, pure, optable (generated), slice
src/crypto/      keccak, secp256k1, safegcd, montfield, towers, weierstrass, bn254, bls12381
src/pq/          ML-DSA (FIPS 204), ML-KEM (FIPS 203) and their Keccak
src/precompile/  EIP-2537, EIP-4844 KZG, map-to-curve, the PQ precompiles 0x12-0x18
src/vm/          interp, tier1, state, world (transactions), precomp, rlp, mpt, root
src/jit/         the ARM64 Tier-2 compiler (jit_arm64.clvr is its own entry)
src/laws/        laws, jit_laws, precomp_laws (proven), tested (property-tested)
jit/             the C host for the JIT (MAP_JIT code cache) and jit/integrate.py
```

## License

Apache License 2.0. See [LICENSE](LICENSE).

The benchmark programs under `deps/evmbench/` come from ipsilon/evm-benchmarks and keep their
upstream license.
