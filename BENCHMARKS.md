# Benchmarks: clever-evm against revm 27.1.0 and alloy-trie 0.9

10 wins, 1 ties, 10 losses over 21 cases (a win or a loss is a median difference of more than 3%). Measured, not projected; every case is listed, losses included.

## How it was measured

- Machine: Apple M5 Max, one benchmark at a time under the host lock (`tools/heavy.sh`).
- clever-evm 81634d6, built by the pinned Clever compiler (1e23a4d5): `clever c --require-noabort`, strict translation validation, then `clang -O3 -mcpu=native` (bench/c/txbench.c).
- revm 27.1.0 (`ref/revm`, `--release`, fat LTO, `codegen-units = 1`, `-C target-cpu=native`, blst and c-kzg without `portable`), timing `transact` (execute, return the state diff, commit nothing) against a `CacheDB` holding the prestate.
- Both engines run the same transaction from the same prestate (bench/cases.py), and before any timing the outcome, gas used, output, logs and the whole post-state must be identical (tests/txtest.py's comparison). Every timed run checks gas and status again.
- clever-evm undoes each transaction with `clever_evm_rollback` (its journal, backwards), inside the timed loop: the counterpart of revm discarding its state diff.
- Each engine runs 5 times, alternating which goes first; each run times enough transactions for about 0.3 s on revm. The table shows the medians.
- The trie rows time the root of N pairs keccak256(i) -> rlp(i + 1) (the shape of a storage trie) against alloy-trie's `HashBuilder` (reth-trie's state-root builder). Both get pre-sorted input, and the roots must match.

## Results

| case | gas | clever-evm | baseline | baseline / clever | |
|---|---:|---:|---:|---:|---|
| fib | 5,121,024 | 2,104.4 us | 2,062.1 us (revm) | 0.98x | tie |
| arith256 | 4,161,021 | 2,137.9 us | 1,951.8 us (revm) | 0.91x | loss |
| divmod256 | 4,521,021 | 4,752.4 us | 3,209.8 us (revm) | 0.68x | loss |
| memory+keccak | 2,401,116 | 3,425.6 us | 3,241.6 us (revm) | 0.95x | loss |
| storage | 3,762,621 | 600.1 us | 856.2 us (revm) | 1.43x | **win** |
| evm-bench/blake2b_huff | 934,875 | 522.3 us | 582.0 us (revm) | 1.11x | **win** |
| evm-bench/blake2b_shifts | 12,098,401 | 5,798.6 us | 6,045.0 us (revm) | 1.04x | **win** |
| evm-bench/sha1_divs | 3,042,886 | 2,376.8 us | 1,941.2 us (revm) | 0.82x | loss |
| evm-bench/sha1_shifts | 2,941,073 | 1,752.1 us | 1,879.1 us (revm) | 1.07x | **win** |
| evm-bench/snailtracer | 161,088,532 | 20,230.0 us | 21,581.2 us (revm) | 1.07x | **win** |
| evm-bench/structarray_alloc | 1,758,892 | 396.8 us | 426.3 us (revm) | 1.07x | **win** |
| evm-bench/swap_math | 24,536 | 1.7 us | 1.9 us (revm) | 1.13x | **win** |
| evm-bench/weierstrudel | 631,153 | 1,073.7 us | 845.4 us (revm) | 0.79x | loss |
| erc20 transfer | 34,276 | 1.3 us | 1.7 us (revm) | 1.33x | **win** |
| uniswap-style swap | 68,219 | 4.6 us | 5.6 us (revm) | 1.22x | **win** |
| sha256 precompile x2000 | 455,012 | 216.4 us | 462.0 us (revm) | 2.14x | **win** |
| ecrecover precompile x200 | 650,060 | 7,625.1 us | 3,034.8 us (revm) | 0.40x | loss |
| keccak256 x20000 (64 B) | 1,621,015 | 3,012.6 us | 2,854.8 us (revm) | 0.95x | loss |
| mpt root, 100 hashed keys | - | 26.7 us | 21.6 us (alloy-trie 0.9.9) | 0.81x | loss |
| mpt root, 1000 hashed keys | - | 279.7 us | 223.9 us (alloy-trie 0.9.9) | 0.80x | loss |
| mpt root, 10000 hashed keys | - | 2,860.2 us | 2,259.9 us (alloy-trie 0.9.9) | 0.79x | loss |

## Notes

- The kernels (fib, arith256, divmod256, memory+keccak, storage) are hand-assembled loops (bench/programs.py); evm-bench/* are the programs of ipsilon/evm-benchmarks (pinned in deps/evmbench, the last call data of each); erc20 and the swap are bench/sol/Amm.sol (solc 0.8.38 --optimize).
- Every engine function is `@noabort(strict)`: memory-safe and trap-free by construction, with no `unsafe`, and with the same buffers on C, Wasm and RV32IM. Those guarantees cost some speed (bounds that cannot be discharged become branches); the losses above include that cost.
- evmone was not built or measured: revm is the only EVM baseline here.
- The small rows (erc20 transfer, the swap, swap_math: 1 to 6 us) measure per-transaction overhead (validation, warm-up of the precompile addresses, gas purchase and refund, the end-of-transaction work; on our side the rollback too) as much as interpretation.
- Where it loses: 256-bit division by a multi-limb divisor (divmod256, sha1_divs, and the MULMOD-heavy weierstrudel) goes through the general Knuth loop over fixed arrays, where ruint is much tighter; ecrecover runs on the generic MontField/ShortWeierstrass curve kit, not on a secp256k1-specific implementation like libsecp256k1 (2.5x slower); the trie builder is 20% slower than alloy-trie's HashBuilder; KECCAK256 and 256-bit MUL/MOD loops are within 5-9%.
- These numbers come from one run on one machine and move by a few percent between runs. Raw medians and every round are in out/bench/*.json.
