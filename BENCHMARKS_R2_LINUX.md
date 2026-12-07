# clever-evm R2 Algorithmic Hillclimb — Linux x86_64 Benchmarks

Apples-to-apples Linux x86_64 comparison of **`clever-evm main` (`6a583eb`)** vs **`clever-evm feat/hillclimb-r2`** vs **`revm 27.1.0`** (with `libsecp256k1` via `secp256k1` crate, `--release`, fat LTO, `target-cpu=native`) and **`alloy-trie 0.9.9`** (`HashBuilder`).

> Note: [BENCHMARKS.md](BENCHMARKS.md) preserves the original Apple M5 Max macOS measurements untouched. This report records the complete Linux x86_64 apples-to-apples comparison on the same host and toolchain.

## Environment & Methodology

- **Host**: Linux `7.0.0-1017-gcp` (`x86_64`), `Intel(R) Xeon(R) CPU @ 2.80GHz` (64 vCPUs)
- **C compiler**: `Ubuntu clang version 18.1.3 (1ubuntu1)` (`-std=c11 -O3 -march=native` via `bench/c/txbench.c` and `-O2 -march=native` via `tests/c/trie.c`)
- **Rust baseline**: `rustc 1.100.0 (0ef1bc386 2026-11-09)` (`revm 27.1.0`, `alloy-trie 0.9.9`, `--locked --release`, `target-cpu=native`)
- **Clever compiler**: `clever` (`CLEVER_TV=strict`, `--require-noabort`)
- **Protocol**: `python3 -I bench/txrun.py --rounds 5` — before timing, every case must match `revm` / `alloy-trie` bit-for-bit (outcome, gas, output, logs, complete post-state / trie root). Five rounds alternate which engine runs first; medians are reported below.

## Results (All 21 Cases)

| Case | Gas | `main` (us) | `R2` (us) | `R2` vs `main` | Baseline (us) | `Base/main` | `Base/R2` | Verdict |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| `fib` | 5,121,024 | 5,872.72 | **5,273.09** | **1.11x** | 4,238.45 | 0.72x | **0.80x** | loss |
| `arith256` | 4,161,021 | 5,621.30 | **4,818.97** | **1.17x** | 3,991.56 | 0.71x | **0.83x** | loss |
| `divmod256` | 4,521,021 | 10,532.50 | **7,609.14** | **1.38x** | 5,961.83 | 0.56x | **0.78x** | loss |
| `memory+keccak` | 2,401,116 | 10,740.67 | **9,588.13** | **1.12x** | 16,162.03 | 1.50x | **1.69x** | **win** |
| `storage` | 3,762,621 | 1,751.94 | **1,618.75** | **1.08x** | 1,829.37 | 1.05x | **1.13x** | **win** |
| `evm-bench/blake2b_huff` | 934,875 | 1,326.40 | **1,214.39** | **1.09x** | 903.24 | 0.69x | **0.74x** | loss |
| `evm-bench/blake2b_shifts` | 12,098,401 | 13,772.28 | **11,448.07** | **1.20x** | 8,940.65 | 0.65x | **0.78x** | loss |
| `evm-bench/sha1_divs` | 3,042,886 | 6,205.38 | **4,009.97** | **1.55x** | 3,463.52 | 0.56x | **0.86x** | loss |
| `evm-bench/sha1_shifts` | 2,941,073 | 4,117.97 | **3,337.23** | **1.23x** | 2,766.12 | 0.67x | **0.83x** | loss |
| `evm-bench/snailtracer` | 161,088,532 | 53,056.46 | **46,075.69** | **1.15x** | 46,026.47 | 0.86x | **1.00x** | **tie** |
| `evm-bench/structarray_alloc` | 1,758,892 | 964.89 | **835.41** | **1.15x** | 763.93 | 0.79x | **0.91x** | loss |
| `evm-bench/swap_math` | 24,536 | 3.92 | **3.24** | **1.21x** | 2.97 | 0.76x | **0.92x** | loss |
| `evm-bench/weierstrudel` | 631,153 | 2,411.85 | **1,744.90** | **1.38x** | 1,430.32 | 0.59x | **0.82x** | loss |
| `erc20 transfer` | 34,276 | 3.38 | **3.07** | **1.10x** | 4.47 | 1.33x | **1.45x** | **win** |
| `uniswap-style swap` | 68,219 | 11.97 | **10.51** | **1.14x** | 15.00 | 1.27x | **1.43x** | **win** |
| `sha256 precompile x2000` | 455,012 | 889.34 | **878.56** | **1.01x** | 1,027.71 | 1.16x | **1.17x** | **win** |
| `ecrecover precompile x200` | 650,060 | 20,525.90 | **6,660.42** | **3.08x** | 9,223.83 | 0.45x | **1.38x** | **win** |
| `keccak256 x20000 (64 B)` | 1,621,015 | 9,452.68 | **8,507.81** | **1.11x** | 15,108.82 | 1.60x | **1.78x** | **win** |
| `mpt root, 100 hashed keys` | — | 78.72 | **61.78** | **1.27x** | 115.33 (alloy) | 1.47x | **1.87x** | **win** |
| `mpt root, 1000 hashed keys` | — | 817.60 | **645.15** | **1.27x** | 1,196.32 (alloy) | 1.46x | **1.85x** | **win** |
| `mpt root, 10000 hashed keys` | — | 8,288.04 | **6,539.11** | **1.27x** | 12,074.67 (alloy) | 1.47x | **1.85x** | **win** |

**Summary**: **21/21 cases improved** over `main` (0 regressions); geometric mean speedup **`1.25x`** over `main`; geometric mean vs `revm`/`alloy-trie` improved from **`0.90x`** (`main`) to **`1.12x`** (`R2`) — **10 wins, 1 tie, 10 losses** (up from 9 wins, 0 ties, 12 losses on `main`; `ecrecover` flipped from `0.45x` loss to **`1.38x` win** over `libsecp256k1`, and `snailtracer` reached **`1.00x` tie** with `revm`).

## Algorithmic Changes in R2

1. **Dedicated 4x64 `secp256k1` (`src/secp256k1.clvr`, wired in `src/precomp.clvr`) — `3.08x` faster `ecrecover` (`1.38x` over `revm`/`libsecp256k1`)**
   - Benchmarked 5x52 (`10,167 us`) vs 4x64 (`6,660 us`) on x86_64; shipped 4x64 redundant representation in `[0, 2^256)` with fast `2^256 == 2^32 + 977 (mod p)` reduction.
   - Optimal 253S+12M `fe4Sqrt` addition chain; 62-bit variable-time Safegcd (`secp4InvMod`) mod `p` and mod `n`; fast 4x64 scalar multiply mod `n`.
   - GLV endomorphism split + 4-scalar simultaneous wNAF with `w=9` precomputed 128-point affine tables for `G` and `phi(G)` + `w=5` global-Z isomorphic odd-multiples table for `R` and `phi(R)`.
   - Complete `a=0` Jacobian `2M+5S` doubling (`dbl-2009-l`), `7M+4S` mixed addition (`madd-2007-bl`), and direct 64-byte `keccakP1600` pubkey hash.
2. **Specialized `ruint`-grade 1/2/3/4-limb `divmod256` & 512/256 `mulmod` (`src/u256.clvr`) — `1.38x`–`1.55x` faster division workloads**
   - Division-free Moller-Granlund Algorithm 2 (`reciprocal` with 256-entry `RECIP_TBL`), Algorithm 6 (`reciprocal2`), and Algorithm 5 (`divrem3by2`).
   - Register-only specialized 1-limb (`div256by64` + quotient-only `div256by64Q` + power-of-2 & `d==1` fast paths), 2-limb (`divmod256By2`), 3-limb (`divmod256By3`), and 4-limb (`divmod256By4` with `q==1` `sub256` fast path) division.
   - Register-only 512/256 `rem512byN` specialized by 1/2/3/4-limb modulus, unrolled 4x4 product in `mulmod256`/`mulFull`, single-sub `addmod256` fast path, and `< 64` fast paths in `shl256`/`shr256`/`byte256`.
3. **Keccak-256 & MPT/RLP Root (`src/keccak.clvr`, `src/mpt.clvr`, `src/rlp.clvr`, `src/root.clvr`) — `1.11x`–`1.27x` faster (`1.85x`–`1.87x` over `alloy-trie`)**
   - Preserved `keccakP1600(s)` intrinsic (retaining ARMv8.2 SHA-3 instructions on Apple M5 Max) while adding direct-lane 32B/64B paths, single-block `< 136B` word-wise direct absorb, and division-free multi-block absorb.
   - Word-wise `commonPrefixNibbles` (`loadBe64` + `clz >> 2`), binary-search `findChildEnd`, zero-copy `putPathDirect` and `prependListHeader`, inline single-key leaf fast path (skipping frame push & 192B memset), 8-byte word copies for child hashes, and compile-time empty trie root constant.
4. **Interpreter Hot-Loop Tightening (`src/interp.clvr`) — `1.08x`–`1.23x` faster across interpreter workloads**
   - Inlined `envWord`, `memLoad`, `memStore`, `isJumpdest`, `pushValue`; moved `OP_KECCAK256` into `evmResume` with inline `off+len <= msize` fast path and empty-hash constant.
   - Specialized `OP_PUSH1`, `OP_PUSH2`, `OP_PUSH32`, `OP_DUP1`, `OP_DUP2`, `OP_SWAP1`, and `b >= 2^255` fast path in `OP_MOD`.
   - Kept cold fields (`refund`, `retOff`, `retLen`, `nlogs`, `lbytes`) in `cs[4..8]` to eliminate GPR spills on `sp`, `pc`, `gas`, `cpad`, `it`.

## Verification & Safety Gate Summary

- **Safety & `@noabort(strict)`**: `14/14` exports `@noabort(strict)`, `0` `unsafe`, `0` trap sites in C and Wasm (`tools/sites.py`), `0` `__builtin_trap()` in emitted C, `CLEVER_TV=strict`.
- **`clever-gate --check-obj`**: **PASS** — `clever_evm.c` (`traps=0, heap=0, obj_traps=0`), `clever_evm.wasm` (`exports=14, imports=0, reach_traps=0`, `wasm-validate --enable-all` valid), `clever_evm.direct.wasm` (`exports=14, imports=0, reach_traps=0`, `wasm-validate --enable-all` valid), `dist/` smoke test (`-Wall -Werror`) PASS.
- **Formal Kernel Proofs (`tools/prove_laws.sh`)**: **90/90 laws proven** (`59` existing + `31` new R2 laws covering secp256k1 field/scalar/GLV/Safegcd/Jacobian/precomp tables, Moller-Granlund reciprocal table across all 256 buckets, `div256`/`mod256`/`mulmod256`, MPT `prependListHeader`/`commonPrefixNibbles`, and Keccak constants), `0` failed, `0` `sorry`, `0` extra axioms; all `4/4` negative controls (`tests/neg/false_law.clvr`) rejected; `7/7` tested laws (`tests/laws/tested.clvr`) PASS.
- **Differential & Randomized Fuzzing (0 disagreements / 0 failures)**:
  - `tests/difftest.py`: 20,000 single-frame programs (`-O2`) + 20,000 (`ASan+UBSan`) vs `revm 27.1.0`
  - `tests/txtest.py`: 5,000 Cancun + 3,000 Prague + 3,000 multi-tx (`x3`) + 3,000 Prague rollback (`x2`) across `-O2`, `ASan+UBSan`, `clever_evm.wasm`, and `clever_evm.direct.wasm` vs `revm 27.1.0` (44,000+ transactions total)
  - `tests/trietest.py`: 100,000 RLP + 9,984 random MPT tries (`-O2`) + 20,000 RLP + 1,994 MPT tries (`ASan+UBSan`) = **11,978 random MPT tries** vs `alloy-trie 0.9.9`
  - Randomized `u256` differential fuzz: **1,050,512** randomized + adversarial edge cases (`divmod256`, `div256`/`div256by64Q`, `mod256`, `addmod256`, `mulmod256`) vs Python arbitrary precision
  - Randomized `ecrecover` differential fuzz: **53,005** randomized + adversarial ECDSA signatures (high-s, low-s, `Q=O`, non-residue `r`, boundary scalars) vs Python reference
