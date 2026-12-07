# Benchmarks

Two rounds on one Apple M5 Max:

- **v0.2.0 (2026-12-07):** the ARM64 JIT and the interpreter against revm, evm2, Guillotine
  and Kingfisher on Paradigm's 9-fixture chart and on `ecrecover`, plus the post-quantum
  transfer. evm2's LLVM JIT was added in a later run of the same harness.
- **R3 (2026-11-26):** the interpreter alone against revm 27.1.0 and alloy-trie, 21 cases.
  It is kept below unchanged.

Both rounds were measured, not projected. Every case is listed, losses included.

## v0.2.0: 8 engines, Paradigm's 9-fixture chart, every Keccak cache off

### How it was measured

- `bench/sota_bench.py --chart --rounds 5`: 5 interleaved rounds, the engine order
  alternating per round, medians per engine. Each run times enough transactions for about
  0.25 s. Before any timing, every engine must agree on gas used and status. The chart
  transactions also match revm's output, logs and full post-state (`tests/chart_parity.py`).
- **Every Keccak cache is off.**
  - evm2 1.0 is built without `alloy-primitives/keccak-cache-global` (`ref/evm2-nocache`).
  - Guillotine runs with `GUILLOTINE_NO_KECCAK_CACHE=1` (`ref/guillotine/guillotineref.c`).
  - revm 27.1.0 (`ref/revm`) has no Keccak cache, and neither does clever-evm.
- Kingfisher is needlefish `6de18ad` (`evm-compare`, `--mode warm` for `kf-int` and
  `--mode jit` for `kf-jit`).
- `clvr-int` is the interpreter. `clvr-jit` is the ARM64 Tier-2 JIT with
  `CLEVER_JIT_THRESHOLD=1`. `baseline` is `clvr-jit` at `2d6abc9`, before the `ecrecover`
  work.
- **Sources:** commit `1689e89`, which is this release's code before the module move.
  - It was built by CleverLang snapshots of the `05ebaffe` line (the four-limb carry chains),
    all ancestors of CleverLang `main` `a28cb5ee`.
  - With `a28cb5ee`, the release tree emits the same C as `1689e89`: function by function,
    587 / 587 definitions for `src/api.clvr` and 167 / 167 for `src/jit/jit_arm64.clvr`,
    after normalising the module-qualified names.
  - The release binaries were not re-timed.
- A "win" in the `wins` counts below is a median more than 3% faster.

### The chart (median time per transaction; `u` = microseconds, `m` = milliseconds)

| fixture | revm | evm2 | guill-int | guill-jit | kf-int | kf-jit | clvr-int | **clvr-jit** | vs kf-jit | vs guill-jit | vs evm2 | vs revm |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| weth | 1.67u | 0.98u | 1.00u | 0.94u | 0.54u | 0.50u | 0.78u | **0.39u** | 1.29x | 2.43x | 2.51x | 4.30x |
| fibonacci-calldata | 25.74u | 13.05u | 8.47u | 1.11u | 4.71u | 0.75u | 7.38u | **0.51u** | 1.48x | 2.19x | 25.75x | 50.79x |
| onchain-lm-v2 | 231.97m | 119.94m | 70.59m | 16.26m | 45.87m | 25.23m | 99.95m | **6.09m** | 4.14x | 2.67x | 19.68x | 38.07x |
| snailtracer | 43.05m | 22.91m | 13.52m | 6.87m | 9.34m | 4.24m | 18.93m | **2.87m** | 1.48x | 2.40x | 7.99x | 15.02x |
| burntpix | 32.74m | 16.73m | 8.61m | 3.86m | 6.14m | 2.87m | 12.59m | **1.97m** | 1.45x | 1.96x | 8.50x | 16.62x |
| erc20_transfer | 4.08m | 2.55m | 2.09m | 1.88m | 1.88m | 1.76m | 2.52m | **1.09m** | 1.62x | 1.73x | 2.34x | 3.74x |
| factorial | 27.03u | 12.13u | 7.50u | 1.60u | 4.79u | 0.92u | 8.50u | **0.54u** | 1.70x | 2.96x | 22.48x | 50.10x |
| curve-stableswap-2pool | 49.41u | 28.30u | 15.87u | 8.86u | 11.75u | 5.62u | 23.26u | **4.92u** | 1.14x | 1.80x | 5.75x | 10.05x |
| hash_10k | 1.91m | 1.46m | 1.29m | 1.25m | 1.22m | 1.19m | 1.42m | **1.16m** | 1.03x | 1.08x | 1.26x | 1.65x |

| clvr-jit against | geomean | wins (>3%) |
|---|---:|---:|
| revm 27.1 | **12.295x** | 9/9 |
| evm2 1.0 | **6.847x** | 9/9 |
| Guillotine interpreter | 4.634x | 9/9 |
| Kingfisher interpreter | 3.227x | 9/9 |
| Guillotine JIT | **2.057x** | 9/9 |
| Kingfisher JIT | **1.560x** | 8/9 (`hash_10k` is 1.03x: faster, within the 3% margin) |
| clvr-int (our interpreter) | 5.449x | 9/9 |

The interpreter on its own (`clvr-int`) has a geomean of 2.257x vs revm and 1.257x vs evm2.
It is 0.851x vs Guillotine's interpreter and 0.592x vs Kingfisher's, so it is slower than
both.

### evm2's LLVM JIT (a later run of the same harness)

evm2's JIT (`crates/jit`, LLVM 23) was timed after the chart above, in one 5-round run of
`bench/sota_bench.py --chart` on the same machine. `clvr-jit` was **2.327x** faster
(geomean, faster on 9 of 9). Both columns below come from that run, so the `clvr-jit`
medians differ slightly from the chart above.

| fixture | evm2-jit | **clvr-jit** | clvr-jit vs evm2-jit |
|---|---:|---:|---:|
| weth | 0.87 µs | **0.40 µs** | 2.17x |
| fibonacci-calldata | 1.02 µs | **0.52 µs** | 1.94x |
| onchain-lm-v2 | 21.65 ms | **6.16 ms** | 3.51x |
| snailtracer | 10.55 ms | **2.95 ms** | 3.58x |
| burntpix | 3.99 ms | **2.08 ms** | 1.92x |
| erc20_transfer | 2.24 ms | **1.11 ms** | 2.02x |
| factorial | 2.05 µs | **0.56 µs** | 3.68x |
| curve-stableswap-2pool | 12.47 µs | **5.12 µs** | 2.44x |
| hash_10k | 1.29 ms | **1.18 ms** | 1.09x |
| **geomean** | | | **2.327x** (9/9) |

How evm2's JIT was built and run:

- **Driver:** `ref/evm2-jit-nocache`. It uses the `tx`/`txbench` protocol, block,
  transaction, prestate and timed scope of `ref/evm2-nocache`, and runs compiled code
  through evm2's own bench runner (`FixedJitRunner`, `crates/cli/benches/evm/jit.rs`).
- **evm2 `71506dc`** (`main`, 2026-12-07), in `deps/evm2-main`. The interpreter column above
  is `4bd2681`, in `deps/evm2`. In the same run, the same driver source built against
  `4bd2681` measured 2.328x, so the newer commit does not change the result.
- **LLVM 23.1.5** (Homebrew `llvm`, `llvm-sys` 231). `llvm-wrap/bin/llvm-config` passes
  Homebrew's `llvm-config` through, minus its z3 entry, which the JIT does not use. Rust
  1.100.1, `--release`, fat LTO, `codegen-units = 1`, `-C target-cpu=native`.
- **Keccak cache off:** built without `alloy-primitives/keccak-cache-global`, as
  `ref/evm2-nocache`.
- **Compilation is outside the timed loop.** Before the warm-up, the driver compiles every
  code in the prestate (evm2's own bench scope) and every code the transaction executes,
  including the code it creates (`EVM2JIT_COMPILE=all+executed`), with evm2's default
  compiler settings and gas metering on. A counting pass found every frame of all 9
  fixtures running compiled, none on the interpreter. Compiling only the prestate
  (`--evm2-jit-prestate-only`, timed as `evm2-jitP`) measured 2.344x.
- **The rest of the run matched the chart above:** `clvr-jit` measured 12.262x vs revm,
  6.804x vs evm2 and 1.591x vs Kingfisher's JIT, all within about 2% of the v0.2.0 geomeans. The
  run also timed `--evm2-jit-interp` (the JIT build's own interpreter, 6.785x) and two
  diagnostic evm2 builds that are not in this repository.

To reproduce it, install Homebrew's `llvm` (23.1), then:

```bash
tools/fetch_evm2.sh
(cd ref/evm2-jit-nocache && cargo build --release --locked)
bench/sota_bench.py --chart --rounds 5
```

`bench/sota_bench.py` adds `evm2-jit` whenever
`ref/evm2-jit-nocache/target/release/evm2ref-jit-nocache` exists. Build it from inside
`ref/evm2-jit-nocache`: cargo reads `.cargo/config.toml`, which holds the native CPU flag
and the LLVM path, from the directory it runs in.

### ecrecover (a transaction that calls precompile 0x01)

The `ecrecover` is the 4x64 secp256k1 of `src/crypto/secp256k1.clvr`. It is pure Clever with
no trap sites: GLV with a shared-Z table of odd multiples, safegcd inversion, and native limb
arithmetic.

| fixture | revm | evm2 | guill-int | guill-jit | kf-int | kf-jit | clvr-int | **clvr-jit** |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| precompile-ecrecover | 14.90u | 14.81u | 14.21u | 14.19u | 12.21u | 12.90u | 12.52u | **12.47u** |
| precompile-ecrecover/ethpandaops | 14.28u | 14.26u | 12.49u | 12.47u | 11.08u | 11.04u | 11.17u | **11.23u** |

| clvr-jit against | geomean | faster on |
|---|---:|---:|
| revm 27.1 | 1.233x | 2/2 |
| evm2 1.0 | 1.228x | 2/2 |
| Guillotine JIT | 1.124x | 2/2 |
| Kingfisher JIT | 1.008x | 1/2 (`precompile-ecrecover`; 0.98x on `ethpandaops`) |
| Kingfisher interpreter | 0.983x | 0/2: still the fastest `ecrecover` here |

The differential receipt for this code: **20,189 / 20,189** recovery transactions match revm,
on the interpreter and on the JIT (`tests/precompile_diff.py --ecrecover-only
--ecrecover-cases 20000`).

### Post-quantum: an ERC-20-style transfer authorised by an ML-DSA signature

`bench/pq_evm_bench.py` runs a hand-assembled token contract. Its balances sit in
ERC-20-style mapping slots, and a transfer emits ERC-20's `Transfer` event. The sender is
keccak(ML-DSA public key), and the transfer carries an ML-DSA signature over the chain id,
token, both owners, amount and nonce. The contract checks the signature with `STATICCALL` to
the fork-2 precompile (0x12 for ML-DSA-44, 0x13 for ML-DSA-65). Then it marks the nonce used,
moves the balance and logs the event. The whole transaction is timed on the JIT
driver: 5 runs, median shown. Before timing, a tampered signature must fail and a replay must
be rejected.

| transaction | median | throughput (1 core) | gas |
|---|---:|---:|---:|
| ML-DSA-44 transfer (clever-evm JIT) | **13.87 us** | **72,112 tx/s** | 170,590 |
| ML-DSA-65 transfer (clever-evm JIT) | **20.62 us** | **48,501 tx/s** | 231,360 |
| ecrecover transaction (clever-evm JIT) | 12.44 us | 80,391 tx/s | 25,676 |
| ecrecover transaction (revm 27.1) | 14.83 us | 67,439 tx/s | 25,676 |

The post-quantum transfer, including the FIPS 204 verification, is faster than revm's
classical `ecrecover` transaction. The precompile addresses and flat gas
charges (`src/precompile/pq_precomp.clvr`) are experimental. They exist only on fork 2,
never on Cancun or Prague. **202 / 202** `STATICCALL` checks pass on the interpreter and on
the JIT: ACVP ML-DSA sigVer and ML-KEM encap/decap vectors, plus length, gas and fork
boundaries.

## R3 (2026-11-26): the interpreter against revm 27.1.0 and alloy-trie 0.9

20 wins, 0 ties, 1 loss over 21 cases (a win or a loss is a median difference of more than 3%). Measured, not projected; every case is listed, losses included.

### How it was measured

- Machine: Apple M5 Max, one benchmark at a time: under the cross-repository benchmark lock (`clever-benchd`, which waits for a 1-minute load average of 6 or less) and the host lock (`tools/heavy.sh`).
- clever-evm R3, built by the pinned Clever compiler (50296b67): `clever c --require-noabort`, strict translation validation, then `clang -O3 -mcpu=native` (bench/c/txbench.c).
- revm 27.1.0 (`ref/revm`, `--release`, fat LTO, `codegen-units = 1`, `-C target-cpu=native`, blst and c-kzg without `portable`), timing `transact` (execute, return the state diff, commit nothing) against a `CacheDB` holding the prestate.
- Both engines run the same transaction from the same prestate (bench/cases.py), and before any timing the outcome, gas used, output, logs and the whole post-state must be identical (tests/txtest.py's comparison). Every timed run checks gas and status again.
- revm's transaction is built once, outside the timed loop, and cloned per iteration (`transact` takes it by value), as the Clever driver parses its case once.
- clever-evm undoes each transaction with `clever_evm_rollback` (its journal, backwards), inside the timed loop: the counterpart of revm discarding its state diff.
- Each engine runs 5 times, alternating which goes first; each run times enough transactions for about 0.3 s on revm. The table shows the medians.
- The trie rows time the root of N pairs keccak256(i) -> rlp(i + 1) (the shape of a storage trie) against alloy-trie's `HashBuilder` (reth-trie's state-root builder). Both get pre-sorted input, and the roots must match.

### Results

| case | gas | clever-evm | baseline | baseline / clever | |
|---|---:|---:|---:|---:|---|
| fib | 5,121,024 | 1,761.2 us | 2,002.1 us (revm) | 1.14x | **win** |
| arith256 | 4,161,021 | 1,527.2 us | 1,898.7 us (revm) | 1.24x | **win** |
| divmod256 | 4,521,021 | 2,580.1 us | 3,043.7 us (revm) | 1.18x | **win** |
| memory+keccak | 2,401,116 | 2,729.3 us | 3,087.8 us (revm) | 1.13x | **win** |
| storage | 3,762,621 | 573.5 us | 830.3 us (revm) | 1.45x | **win** |
| evm-bench/blake2b_huff | 934,875 | 462.3 us | 570.5 us (revm) | 1.23x | **win** |
| evm-bench/blake2b_shifts | 12,098,401 | 4,424.4 us | 5,587.4 us (revm) | 1.26x | **win** |
| evm-bench/sha1_divs | 3,042,886 | 1,541.0 us | 1,853.3 us (revm) | 1.20x | **win** |
| evm-bench/sha1_shifts | 2,941,073 | 1,344.7 us | 1,688.8 us (revm) | 1.26x | **win** |
| evm-bench/snailtracer | 161,088,532 | 16,792.6 us | 20,607.3 us (revm) | 1.23x | **win** |
| evm-bench/structarray_alloc | 1,758,892 | 323.5 us | 381.9 us (revm) | 1.18x | **win** |
| evm-bench/swap_math | 24,536 | 1.4 us | 1.7 us (revm) | 1.24x | **win** |
| evm-bench/weierstrudel | 631,153 | 724.0 us | 783.0 us (revm) | 1.08x | **win** |
| erc20 transfer | 34,276 | 1.1 us | 1.5 us (revm) | 1.41x | **win** |
| uniswap-style swap | 68,219 | 3.9 us | 5.4 us (revm) | 1.36x | **win** |
| sha256 precompile x2000 | 455,012 | 203.6 us | 434.8 us (revm) | 2.14x | **win** |
| ecrecover precompile x200 | 650,060 | 3,037.6 us | 2,898.4 us (revm) | 0.95x | loss |
| keccak256 x20000 (64 B) | 1,621,015 | 2,448.2 us | 2,776.6 us (revm) | 1.13x | **win** |
| mpt root, 100 hashed keys | - | 17.9 us | 21.1 us (alloy-trie 0.9.9) | 1.18x | **win** |
| mpt root, 1000 hashed keys | - | 193.0 us | 228.2 us (alloy-trie 0.9.9) | 1.18x | **win** |
| mpt root, 10000 hashed keys | - | 1,985.0 us | 2,229.1 us (alloy-trie 0.9.9) | 1.12x | **win** |

### Notes

- The kernels (fib, arith256, divmod256, memory+keccak, storage) are hand-assembled loops (bench/programs.py); evm-bench/* are the programs of ipsilon/evm-benchmarks (pinned in deps/evmbench, the last call data of each); erc20 and the swap are bench/sol/Amm.sol (solc 0.8.38 --optimize).
- Every engine function is `@noabort(strict)`: memory-safe and trap-free by construction, with no `unsafe`, and with the same buffers on C, Wasm and RV32IM. Those guarantees cost some speed (bounds that cannot be discharged become branches); the losses above include that cost.
- evmone was not built or measured: revm is the only EVM baseline here.
- The small rows (erc20 transfer, the swap, swap_math: 1 to 6 us) measure per-transaction overhead (validation, warm-up of the precompile addresses, gas purchase and refund, the end-of-transaction work; on our side the rollback too) as much as interpretation.
- R3 against R2 (same machine): the trie rows went from 0.84x to 1.12x-1.18x by hashing sibling leaves in pairs on `keccakP1600x2` (two Keccak states in the two lanes of one stream of Armv8.2 SHA-3 instructions, which costs about what one state does); weierstrudel from 0.96x to 1.08x by keeping MULMOD's normalized modulus and reciprocal across instructions; ecrecover from 0.92x to 0.95x by the 3M + 4S doubling. The interpreter rows are unchanged within noise: the new compiler alone (50296b67, R2 sources) measured 16 wins / 5 losses, and branch hints in the dispatch loop made it slower (fib 0.90x), so it has none.
- Where it loses: `ecrecover` (0.95x) against revm's libsecp256k1. A profile of one recovery (macOS `sample`, before the R3 doubling): doublings 34%, additions 37%, the square root 11%, the two inversions 8%, the rest of the ladder 7%. Not tried: a wider precomputed table for G (libsecp256k1's is much larger than our w = 9) and table-driven divsteps; by the profile each is worth a few percent at most.
- These numbers come from one run on one machine and move by a few percent between runs. Raw medians and every round are in bench/results-2026-11-26-r3-m5max.json (clever-evm R3).
