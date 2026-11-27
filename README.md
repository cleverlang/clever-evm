# clever-evm

An Ethereum execution engine written in [Clever](../cleverlang). It covers the Cancun and
Prague (Pectra) EVM, every precompile 0x01-0x11, strict RLP, the Merkle Patricia Trie and
the state root. Every export is `@noabort(strict)`. There is no `unsafe`, no heap and no
trap site in the C or Wasm build. It ships as one C file with its header (`dist/`) and two
Wasm builds, and it runs unchanged inside clever-zkvm's RV32IM executor.

| | |
|---|---|
| Engine | 4,708 lines of Clever (12,310 in `src/` with the vendored crypto, the laws and the generated tables) |
| Scope | Every Cancun/Prague opcode. Calls, creates, EIP-6780 self-destruct. Transactions of types 0-4: EIP-1559, 2930, 4844, 3651, 3860, 7610, 7623 and 7702. All precompiles: ecrecover, sha256, ripemd160, identity, modexp, alt_bn128 add/mul/pairing, blake2f, KZG point evaluation, and the seven BLS12-381 operations of EIP-2537 including map-to-curve. Strict RLP, MPT and the state root |
| Safety | 14/14 exports `@noabort(strict)` and proven (`--require-noabort` on C and both Wasm routes). 0 trap sites on C and Wasm (`tools/sites.py`). Strict translation validation. No heap: the engine runs in buffers the host passes |
| Proofs | 90 laws proven by Clever's kernel and Lean 4.34 (59 baseline + 31 R2 laws covering dedicated 4x64 secp256k1, specialized divmod256/mulmod, Keccak and MPT), each proven on its own (`tools/prove_laws.sh`). Covered: 256-bit arithmetic, shifts, BYTE, SIGNEXTEND, the division family by zero, SSTORE gas and refunds, call gas, memory gas (monotone, no underflow), stack height, RLP canonicality and roundtrips, trie nibbles, secp256k1 field reduction & curve identities. One negative control per tactic. Euclid for DIV/MOD/ADDMOD/MULMOD, the interpreter's cached MULMOD and the secp256k1 field halving are **tested, not proven** (9 laws, `src/tested.clvr`) |
| Official vectors | execution-spec-tests v5.4.0 state tests, Cancun + Prague: **35,716 pass, 0 fail, 0 skip** (`tests/eest.py`) |
| Differential | Against revm 27.1.0 and alloy-rlp / alloy-trie, under ASan/UBSan and in both Wasm builds. Single frames, whole transactions with the full post-state (Cancun and Prague, with precompile inputs), several transactions on one state, rollback-then-rerun, RLP items and trie roots. 0 disagreements in every run |
| zkVM | `tools/build_rv32.sh` + `tools/run_rv32.sh`: RV32IM only, 793k instructions. A transaction and its state root take about 370k cycles in clever-zkvm's executor, with the native build's gas and root |
| Speed | See [BENCHMARKS.md](BENCHMARKS.md), which lists every case, the losses included: **20 wins, 0 ties, 1 loss** against revm 27.1.0 & alloy-trie 0.9.9 on an M5 Max (R3; R2 was 16 / 0 / 5). The trie builder now beats alloy-trie (1.12x-1.18x, sibling leaves hashed in pairs on `keccakP1600x2`), weierstrudel beats revm (1.08x, MULMOD keeps its normalized modulus); ecrecover is the one loss (0.95x against libsecp256k1). [BENCHMARKS_R2_LINUX.md](BENCHMARKS_R2_LINUX.md) is the earlier R2 round on Linux x86_64 |

Start with [docs/DESIGN.md](docs/DESIGN.md) for the architecture, the status codes, the
buffer sizing rules and the status table.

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
against `dist/` with `-Wall -Werror` by the gate.

## Check it

```
tools/fetch_deps.sh && tools/fetch_fixtures.sh   # pinned compiler, EEST fixtures (by SHA-256)
tests/run.sh            # the gate: proofs, safety, build + RV32, differential, EEST, dist/
tests/run.sh --full     # 3 seeds, larger runs, EEST under ASan/UBSan
python3 -I bench/txrun.py --json out/bench/r.json   # run under tools/heavy.sh
```

The gate takes the host lock (`tools/heavy.sh`) part by part; do not wrap it in heavy.sh.
Third-party bugs found while testing go only to the private disclosure inbox, never into
this repository; none have been found so far.
