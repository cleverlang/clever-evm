# clever-evm

An Ethereum execution engine written in [Clever](https://github.com/cleverlang/cleverlang). It covers
the Cancun and Prague (Pectra) EVM, every precompile 0x01-0x11, strict RLP, the Merkle
Patricia Trie and the state root. Every export is `@noabort(strict)`. There is no `unsafe`,
no heap and no trap site in the C or Wasm build. It ships as one C file with its header
(`dist/`) and two Wasm builds, and it runs unchanged inside clever-zkvm's RV32IM executor.

v0.2.0 adds three opt-in parts, all in Clever too:

- an **ARM64 Tier-2 JIT** for Apple Silicon (`src/jit/`, `tools/build_jit.sh`). It is written
  in Clever, with no LLVM and no Cranelift.
- a **secp256k1 `ecrecover`** in Clever with no trap sites (4x64 limbs, GLV, safegcd
  inversion).
- **post-quantum precompiles** on an experimental fork: FIPS 204 ML-DSA-44/65/87 verify and
  FIPS 203 ML-KEM-768/1024, at 0x12-0x18 (`src/precompile/pq_precomp.clvr`).

| | |
|---|---|
| Speed | Paradigm's 9-fixture chart, 8 engines, every Keccak cache off. The JIT's geometric-mean speedup: **1.56x vs Kingfisher JIT**, **2.06x vs Guillotine JIT**, **6.85x vs evm2**, **12.30x vs revm 27.1**. It is faster than every other engine on all 9 fixtures (8/9 by more than 3% against Kingfisher JIT; `hash_10k` is 1.03x). See [BENCHMARKS.md](BENCHMARKS.md) |
| ecrecover | 12.47 us (`precompile-ecrecover`) and 11.23 us (`ethpandaops`). That is 1.008x the geometric mean of Kingfisher JIT, 1.12x Guillotine JIT and 1.23x revm. Kingfisher's interpreter is still faster on both fixtures (0.98x) |
| Post-quantum | An ERC-20-style token transfer authorised by an ML-DSA-44 signature runs end to end on the JIT in **13.87 us (72,112 tx/s on one core)**. revm's classical `ecrecover` transaction takes 14.83 us. ML-DSA-65: 20.62 us (48,501 tx/s) |
| Scope | Every Cancun/Prague opcode. Calls, creates, EIP-6780 self-destruct. Transactions of types 0-4: EIP-1559, 2930, 4844, 3651, 3860, 7610, 7623 and 7702. All precompiles: ecrecover, sha256, ripemd160, identity, modexp, alt_bn128 add/mul/pairing, blake2f, KZG point evaluation, and the seven BLS12-381 operations of EIP-2537 including map-to-curve. Strict RLP, MPT and the state root |
| Safety | 14/14 exports `@noabort(strict)` and proven (`--require-noabort` on C and both Wasm routes). 0 trap sites in `src/api.clvr` (C and Wasm), `src/jit/jit_arm64.clvr` and `src/jit/jit_cfg.clvr` (`tools/sites.py`). Strict translation validation (`CLEVER_TV=strict`). No heap: the engine runs in buffers the host passes |
| Proofs | **190 laws proven** by Clever's kernel (bit-blasting with LRAT certificates, and Lean 4.34), each on its own. No `sorry`, and no axiom beyond the set that cleverlang's `tools/proof_audit.lean` allows (`CLEVER_PROOF_AUDIT`). 90 engine laws (`src/laws/laws.clvr`), 71 JIT laws (`src/laws/jit_laws.clvr`: encodings, gas and refund fast paths, carries) and 29 precompile laws (`src/laws/precomp_laws.clvr`: BN254 / BLS12-381 field inversion, curve equations, group axioms). 4 negative controls, one per tactic, are rejected. 9 more laws are **tested, not proven** (`src/laws/tested.clvr`) |
| Official vectors | execution-spec-tests v5.4.0 state tests, Cancun + Prague: **35,716 pass, 0 fail, 0 skip**, on the interpreter and on the JIT (`tests/eest.py`) |
| Differential | Against revm 27.1.0 and alloy-rlp / alloy-trie, under ASan/UBSan and in both Wasm builds. **20,189 / 20,189** `ecrecover` transactions match revm, on the interpreter and on the JIT. The 9 chart fixtures match revm's output, gas, logs and post-state (`tests/chart_parity.py`). **202 / 202** `STATICCALL` checks of the PQ precompiles pass on both drivers: ACVP ML-DSA sigVer and ML-KEM encap/decap vectors, plus length, gas and fork boundaries (`bench/pq_evm_bench.py`) |
| zkVM | `tools/build_rv32.sh`: the engine as a clever-zkvm guest, RV32IM only. For v0.2.0 that is 1,313,605 instructions, all in the zkVM ISA. `tools/run_rv32.sh` runs a transaction and its state root in clever-zkvm's executor. In R3 that took about 370k cycles with the native build's gas and root; the executor run was not repeated for v0.2.0 |

Start with [docs/DESIGN.md](docs/DESIGN.md) for the architecture, the status codes, the
buffer sizing rules and the status table.

## Layout

A CleverLang 0.2.1 package (`clever.toml`, `package evm`) in the `src/` module layout, one
module per directory. The imports form one acyclic graph: core <- crypto <- precompile
(<- pq) <- vm <- jit. The root module sits over vm, and `src/laws/` over everything.

```
src/api.clvr     the 14 exports (C ABI / Wasm)
src/core/        u256, gas, pure, optable (generated), slice
src/crypto/      keccak, secp256k1, safegcd, montfield, towers, weierstrass, bn254, bls12381
src/pq/          ML-DSA (FIPS 204), ML-KEM (FIPS 203) and their Keccak
src/precompile/  EIP-2537, EIP-4844 KZG, map-to-curve, the PQ precompiles 0x12-0x18
src/vm/          interp, tier1, state, world (transactions), precomp, rlp, mpt, root
src/jit/         the ARM64 Tier-2 compiler (jit_arm64.clvr is its own entry)
src/laws/        laws, jit_laws, precomp_laws (proven), tested (property-tested)
jit/             the C host for the JIT (MAP_JIT code cache) and jit/integrate.py, which hooks it into the generated C
```

## Use

```c
#include "clever_evm.h"   // dist/clever_evm.h
// load accounts and slots into tables you allocate (clever_evm_table_init,
// clever_evm_code_init, clever_evm_account_put, clever_evm_storage_put), then
clever_evm_transact(fork, tx, 32, calldata, n, accesslist, na, auths, nau, env, ...);
clever_evm_state_root(...);   // the post-state root
clever_evm_rollback(...);     // or undo the transaction
```

`tests/c/smoke.c` is a complete example (one transaction and its state root). It is built
against `dist/` with `-Wall -Werror` by the gate. `dist/` is the portable interpreter. The
JIT is a separate build for Apple Silicon (`tools/build_jit.sh`, which also builds the
`*-jit` drivers and runs `jit_test`). Fork 2 (`clever_evm_transact(2, ...)`) is Prague plus
the experimental PQ precompiles. Forks 0 (Cancun) and 1 (Prague) do not have them.

## Check it

```
tools/fetch_fixtures.sh   # EEST fixtures (by SHA-256)
tests/run.sh            # the gate: proofs, safety, build + RV32, differential, EEST, dist/
tests/run.sh --full     # 3 seeds, larger runs, EEST under ASan/UBSan
tools/heavy.sh tools/build_jit.sh                # the JIT drivers and jit_test (macOS arm64)
tools/heavy.sh tools/prove_jit_laws.sh           # likewise prove_laws.sh, prove_precomp_laws.sh
```

The compiler is CleverLang `main` at `a28cb5ee` (0.2.1; `deps/clever/COMMIT`). Point
`deps/clever/clever` at a build of it or set `CLEVER_BIN`. The gate takes the host lock
(`tools/heavy.sh`) part by part, so do not wrap it in heavy.sh. Third-party bugs found while
testing go only to the private disclosure inbox, never into this repository; none have been
found so far.
