# perf/c2-evm: hill-climb log

Branch `perf/c2-evm`, fast-forwarded to `origin/main` (v0.3.0, 1646e99) before any change:
the old branch tip (e49732e) was 79 commits behind main and had none of the JITs.
Compiler: CleverLang 0.4.2 (`clever-0.4.2/bin/clever`, `CLEVER_BIN`). Machine: Apple M5 Max,
shared with 20+ other agents (load average 60-220 during this sprint), so the signal is retired
instructions and cycles per transaction (`proc_pid_rusage`, min of 3 runs, the warm-up
subtracted), not wall time.

## Baseline (main 1646e99 built by 0.4.2)

`$S/perf.py`: every case of bench/cases.py and evm2's fixtures, on revm 27.1.0, the
interpreter (`clvr-int`) and the ARM64 JIT (`clvr-jit`, `CLEVER_JIT_THRESHOLD=1`). Ratios are
revm cycles / ours. Cases where we lose or barely win against revm:

| case | revm kcyc | int kcyc | jit kcyc | int vs revm | jit vs revm |
|---|---:|---:|---:|---:|---:|
| bls12-381 g1_add | 13.00 | 17.44 | 16.75 | 0.75x | 0.78x |
| bls12-381 g1_add (ethpandaops) | 13.90 | 17.27 | 16.15 | 0.81x | 0.86x |
| bls12-381 g2_add | 15.39 | 19.50 | 21.90 | 0.79x | 0.70x |
| bls12-381 g2_add (ethpandaops) | 16.78 | 19.30 | 19.75 | 0.87x | 0.85x |
| bls12-381 map_fp_to_g1 | 340.94 | 355.92 | 355.10 | 0.96x | 0.96x |
| blake2 200k rounds | 6006 | 6664 | 6515 | 0.90x | 0.92x |
| blake2 1024 rounds | 33.04 | 35.78 | 33.13 | 0.92x | 1.00x |
| univ2_router | 4.50 | 4.71 | 0.47 | 0.96x | 9.52x |
| ecrecover x200 (tx) | 13792 | 10851 | 13112 | 1.27x | 1.05x |
| ecrecover (evm2 fixture) | 73.55 | 59.25 | 62.95 | 1.24x | 1.17x |
| weierstrudel | 3987 | 3339 | 2850 | 1.19x | 1.40x |
| keccak256 x20000 | 12327 | 11763 | 9638 | 1.05x | 1.28x |

Raw: `bench/results/c2-baseline.json` (copied from the scratch run).

## Profiles (macOS `sample`, self time)

- bls12-381 g1_add / g2_add: `Bls12Fp.inv` 988 of ~1500 samples (66%). Each add converts
  its sum to affine: one constant-time safegcd inversion (12 batches of 59 divsteps, 7-limb
  updates) dominates. Inputs are public, so constant time buys nothing here.
- map_fp_to_g1: `BlsJ1.dbl` 27%, `mulNoCarry` 26%, `blsFpSqrt` 23%, `Bls12Fp.inv` 18%.
- weierstrudel (JIT): `mulmod256Cached` 1172 of ~1400 samples (84%): four dependent
  5-by-4 limb division steps per MULMOD.
- divmod256 (JIT): `div256` 784, `addmod256` 272.
- ecrecover: `secp4Mul2` 1175 of ~1550 (76%).
- precompile-identity / small txs: `clever_evm_transact` itself, `jWord4`, `tFind`, `txEnd`,
  `clever_evm_rollback`: per-transaction overhead.
- snailtracer (int): `evmRunT1` 1218 of ~1550 (Tier 1 loop).

## Changes

### 1. Variable-time safegcd for public field inversions (`MontField.invVar`)

A new `MontField.invVar` (and `QuadExt.invVar` / `CubicExt.invVar` above it) runs `invPlainVar`: libsecp256k1-style variable-time divsteps
(`gcdStepsVar`, 62 per batch: zero runs shifted out at once, up to 6 bits cancelled per step
with a short inverse), stopping when g = 0 and dropping the emptied top limbs of f and g.
`inv` itself stays the constant-time safegcd: making `inv` variable-time first made the kernel
law `precomp_bn254_fp_fp2_inv_roundtrip` (proof by lean: rfl) time out at 500 s, so the callers
on public data switch instead: `toAffine`, ECDSA verify's scalar inverse, the final
exponentiations, map-to-curve, the G2 decompression batch inverse and KZG. `invSecret` is
untouched. New tested law `inv_var_matches`: `invVar = inv` on BN254 and BLS12-381 Fp.

Micro (`$S/iv`, 60k iterations): BLS12-381 Fp 40,393 -> 13,831 instructions, 11,813 -> 6,651
cycles; BN254 Fp 20,113 -> 8,458 instructions, 5,918 -> 4,194 cycles. 49,932 inputs (0, 1,
m - 1, m / 2, every 2^i, m - 2^i, 2^i - 1, short and full random) against Python's
`pow(a, -1, m)`: 0 mismatches.

### 2. MULMOD by a 256-bit reciprocal of the cached modulus

`mulmod256Cached` keeps, from a modulus's second use, v = floor((2^512 - 1) / d) - 2^256 of the
normalized modulus (computed once by four division steps) and reduces the 512-bit product with
Moeller-Granlund 2-by-1 division in 256-bit words: one quotient from one 4x4 product that
does not wait on itself, instead of four dependent quotient limbs. It falls back to the old
path when the product's high half is not below n (neither factor reduced). The cache grew from
10 to 15 words (interpreter, Tier 1, the JIT's C frame `jit_modulus`, the tested law).

Micro (`$S/mm`, 5M MULMODs): BN254 p 192.5 -> 103.3 cycles, secp256k1 p 185.6 -> 96.0 cycles
(432 -> 361 instructions). 60,002 cases (random, edge limbs, reduced and unreduced factors,
moduli 2^192 .. 2^256 - 1, cache hits and misses) against Python: 0 mismatches. The tested
law `mulmod_cached` now also covers the reciprocal path.

### 3. RIPEMD-160 with both lines written out

The 80 steps of each line unrolled with their word, rotation and constant (the round function
selection and the table lookups disappear). 2,300 inputs (every length 0..299, random up to
5000 bytes) against hashlib: 0 mismatches.

### Tried and reverted

- `invPlainVar` for 4 limbs through secp256k1.clvr's register-resident `secp4InvMod`: BN254
  8,458 -> 8,695 instructions, 4,194 -> 4,311 cycles. Slower; reverted.

## Results (changes 1-4 together, build `w2`)

Retired instructions (k) and cycles (k) per transaction, min of 3 runs, load average 150-350
(cycles are noisy, instructions are not):

| case | base int | new int | base jit | new jit | revm |
|---|---:|---:|---:|---:|---:|
| bls12-381 g1_add | 64.84 / 17.47 | 38.05 / 12.65 | 64.85 / 15.82 | 38.09 / 12.22 | 48.86 / 13.00 |
| bls12-381 g1_add (ethpandaops) | 64.76 / 16.73 | 37.81 / 12.15 | 64.72 / 16.74 | 37.76 / 12.43 | 49.12 / 13.90 |
| bls12-381 g2_add | 88.52 / 22.98 | 61.02 / 17.49 | 88.53 / 21.28 | 61.05 / 17.07 | 71.51 / 15.39 |
| bls12-381 g2_add (ethpandaops) | 88.41 / 23.20 | 62.31 / 18.42 | 88.37 / 23.05 | 62.31 / 18.69 | 71.52 / 16.78 |
| bls12-381 map_fp_to_g1 | 526.78 / 144.39 | 473.99 / 107.15 | 517.30 / 106.13 | 471.62 / 121.93 | 459.77 / 118.80 |
| ripemd160 1024 B | 85.61 / 13.14 | 30.43 / 8.37 | 85.52 / 12.79 | 30.26 / 8.37 | 33.50 / 13.21 |
| blake2 1024 rounds | 133.83 / 38.49 | 134.13 / 33.45 | 133.98 / 36.59 | 133.31 / 34.47 | 158.71 / 33.04 |
| weierstrudel | 11225 / 3328 | 11157 / 2679 | 9495 / 2963 | 9357 / 2185 | 11641 / 3987 |

- g1_add goes from 0.75x revm to about 1.05x (a loss becomes a win); g2_add from 0.70-0.79x to
  about 0.88x (still a loss: the Fp2 inverse plus input decoding).
- ripemd160 1 KiB: 2.8x fewer instructions, 1.57x fewer cycles; now 1.58x revm (was 1.0x).
- weierstrudel: 1.24x faster on the interpreter, 1.36x on the JIT: 1.82x revm (was 1.35x).
- blake2: about 10% fewer cycles (instructions unchanged: clang had already kept the state
  in registers).

Verification of `w2` (all against revm 27.1.0 where a reference is involved):
- tests/precompile_diff.py: 803/803 transactions match revm on the interpreter and on the JIT.
- tests/txtest.py: 3,000 Cancun transactions (interpreter) and 1,500 Prague (JIT), 0
  disagreements. tests/trietest.py 5,000 RLP + 500 tries, 0 disagreements. jit_test ok.
- `clever test src/laws/tested.clvr --n 2000`: 10 laws, 10 ok (inv_var_matches and the
  extended mulmod_cached included).
- tests/eest.py (execution-spec-tests v5.4.0, Cancun + Prague): 35,716 pass, 0 fail, 0 skip.
- Kernel laws re-proven on the new sources (tools/prove_laws.sh): addmod_zero, mulmod_zero,
  mulmod_zero_lhs, mulmod_zero_rhs, secp_inv_roundtrip: 5/5; tools/prove_precomp_laws.sh
  precomp_bn254_fp_fp2_inv_roundtrip, precomp_bls12381_fp_fp2_inv_roundtrip: 2/2. The full
  200-law run was not repeated (each full compile took 25-40 min at a load average of 100-350).
- dist/ regenerated by tools/dist.sh with CLEVER_TV=strict (0.4.2; main's dist/ came from
  0.2.3): its narrow C is byte-identical to the verified build's; tests/c/smoke.c builds with
  -Wall -Werror and runs; both Wasm builds pass wasm-validate and tests/txtest.py (300 Cancun
  on clever_evm.wasm, 200 Prague on clever_evm.direct.wasm, 0 disagreements).

## Commits

- cb4dfc3 precompiles: variable-time field inverse for public points; MULMOD by a cached
  reciprocal; unrolled RIPEMD-160 and BLAKE2f
- (next) dist: rebuilt from cb4dfc3 by CleverLang 0.4.2

## Next bottlenecks (measured, not attacked)

- bls12-381 g2_add (0.88x revm): `Bls12Fp.invVar` 437, `Bls12Fp2.mul` 302, `blsFpAt` 206 of
  ~1500 samples. Input decoding (blsFpAt: range check + Montgomery conversion) is 14%.
- map_fp_to_g1 (~1x revm): `mulNoCarry` 718, `blsFpSqrt` 409 (an exponentiation by (p+1)/4;
  an addition chain would save some products), `BlsJ1.dbl` 398.
- bn254 add: `BnFp.invVar` 1006 of ~1700 samples (already 1.16x revm).
- ecrecover: `secp4Mul2` 76% (already 1.17-1.27x revm).
- 0 `unsafe`; every export still compiles under `--require-noabort`.
