# Benchmarks: clever-evm against revm 27.1.0 and alloy-trie 0.9

7 wins, 4 ties, 10 losses over 21 cases (a win or a loss is a median difference of more than 3%). Measured, not projected; every case is listed, losses included.

## How it was measured

- Machine: Apple M5 Max, one benchmark at a time under the host lock (`tools/heavy.sh`).
- clever-evm 482a5f7, built by the pinned Clever compiler (1e23a4d5): `clever c --require-noabort`, strict translation validation, then `clang -O3 -mcpu=native` (bench/c/txbench.c).
- revm 27.1.0 (`ref/revm`, `--release`, fat LTO, `codegen-units = 1`, `-C target-cpu=native`, blst and c-kzg without `portable`), timing `transact` (execute, return the state diff, commit nothing) against a `CacheDB` holding the prestate.
- Both engines run the same transaction from the same prestate (bench/cases.py), and before any timing the outcome, gas used, output, logs and the whole post-state must be identical (tests/txtest.py's comparison). Every timed run checks gas and status again.
- revm's transaction is built once, outside the timed loop, and cloned per iteration (`transact` takes it by value), as the Clever driver parses its case once.
- clever-evm undoes each transaction with `clever_evm_rollback` (its journal, backwards), inside the timed loop: the counterpart of revm discarding its state diff.
- Each engine runs 5 times, alternating which goes first; each run times enough transactions for about 0.3 s on revm. The table shows the medians.
- The trie rows time the root of N pairs keccak256(i) -> rlp(i + 1) (the shape of a storage trie) against alloy-trie's `HashBuilder` (reth-trie's state-root builder). Both get pre-sorted input, and the roots must match.

## Results

| case | gas | clever-evm | baseline | baseline / clever | |
|---|---:|---:|---:|---:|---|
| fib | 5,121,024 | 2,055.7 us | 2,057.2 us (revm) | 1.00x | tie |
| arith256 | 4,161,021 | 2,068.1 us | 1,942.4 us (revm) | 0.94x | loss |
| divmod256 | 4,521,021 | 4,735.5 us | 3,212.8 us (revm) | 0.68x | loss |
| memory+keccak | 2,401,116 | 3,403.4 us | 3,216.3 us (revm) | 0.95x | loss |
| storage | 3,762,621 | 593.6 us | 853.4 us (revm) | 1.44x | **win** |
| evm-bench/blake2b_huff | 934,875 | 519.5 us | 574.5 us (revm) | 1.11x | **win** |
| evm-bench/blake2b_shifts | 12,098,401 | 5,795.6 us | 5,870.3 us (revm) | 1.01x | tie |
| evm-bench/sha1_divs | 3,042,886 | 2,340.5 us | 1,908.7 us (revm) | 0.82x | loss |
| evm-bench/sha1_shifts | 2,941,073 | 1,720.7 us | 1,726.4 us (revm) | 1.00x | tie |
| evm-bench/snailtracer | 161,088,532 | 20,062.3 us | 20,988.9 us (revm) | 1.05x | **win** |
| evm-bench/structarray_alloc | 1,758,892 | 391.6 us | 386.8 us (revm) | 0.99x | tie |
| evm-bench/swap_math | 24,536 | 1.7 us | 1.8 us (revm) | 1.07x | **win** |
| evm-bench/weierstrudel | 631,153 | 1,057.2 us | 812.8 us (revm) | 0.77x | loss |
| erc20 transfer | 34,276 | 1.2 us | 1.5 us (revm) | 1.27x | **win** |
| uniswap-style swap | 68,219 | 4.4 us | 5.3 us (revm) | 1.21x | **win** |
| sha256 precompile x2000 | 455,012 | 210.0 us | 442.6 us (revm) | 2.11x | **win** |
| ecrecover precompile x200 | 650,060 | 7,229.4 us | 2,966.4 us (revm) | 0.41x | loss |
| keccak256 x20000 (64 B) | 1,621,015 | 3,062.5 us | 2,831.7 us (revm) | 0.92x | loss |
| mpt root, 100 hashed keys | - | 34.7 us | 27.1 us (alloy-trie 0.9.9) | 0.78x | loss |
| mpt root, 1000 hashed keys | - | 370.5 us | 288.9 us (alloy-trie 0.9.9) | 0.78x | loss |
| mpt root, 10000 hashed keys | - | 3,285.4 us | 2,618.5 us (alloy-trie 0.9.9) | 0.80x | loss |

## Notes

- The kernels (fib, arith256, divmod256, memory+keccak, storage) are hand-assembled loops (bench/programs.py); evm-bench/* are the programs of ipsilon/evm-benchmarks (pinned in deps/evmbench, the last call data of each); erc20 and the swap are bench/sol/Amm.sol (solc 0.8.38 --optimize).
- Every engine function is `@noabort(strict)`: memory-safe and trap-free by construction, with no `unsafe`, and with the same buffers on C, Wasm and RV32IM. Those guarantees cost some speed (bounds that cannot be discharged become branches); the losses above include that cost.
- evmone was not built or measured: revm is the only EVM baseline here.
- The small rows (erc20 transfer, the swap, swap_math: 1 to 6 us) measure per-transaction overhead (validation, warm-up of the precompile addresses, gas purchase and refund, the end-of-transaction work; on our side the rollback too) as much as interpretation.
- Where it loses: 256-bit division by a multi-limb divisor (divmod256, sha1_divs, and the MULMOD-heavy weierstrudel) goes through the general Knuth loop over fixed arrays, where ruint is much tighter; ecrecover runs on the generic MontField/ShortWeierstrass curve kit, not on a secp256k1-specific implementation like libsecp256k1 (2.5x slower); the trie builder is 20% slower than alloy-trie's HashBuilder; KECCAK256 and 256-bit MUL/MOD loops are within 5-9%.
- These numbers come from one run on one machine and move by a few percent between runs. Raw medians and every round are in bench/results-2026-11-24.json (clever-evm 482a5f7).
