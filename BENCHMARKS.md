# Benchmarks: clever-evm against revm 27.1.0 and alloy-trie 0.9

16 wins, 0 ties, 5 losses over 21 cases (a win or a loss is a median difference of more than 3%). Measured, not projected; every case is listed, losses included.

## How it was measured

- Machine: Apple M5 Max, one benchmark at a time under the host lock (`tools/heavy.sh`).
- clever-evm 8d8b6b8, built by the pinned Clever compiler (1e23a4d5): `clever c --require-noabort`, strict translation validation, then `clang -O3 -mcpu=native` (bench/c/txbench.c).
- revm 27.1.0 (`ref/revm`, `--release`, fat LTO, `codegen-units = 1`, `-C target-cpu=native`, blst and c-kzg without `portable`), timing `transact` (execute, return the state diff, commit nothing) against a `CacheDB` holding the prestate.
- Both engines run the same transaction from the same prestate (bench/cases.py), and before any timing the outcome, gas used, output, logs and the whole post-state must be identical (tests/txtest.py's comparison). Every timed run checks gas and status again.
- revm's transaction is built once, outside the timed loop, and cloned per iteration (`transact` takes it by value), as the Clever driver parses its case once.
- clever-evm undoes each transaction with `clever_evm_rollback` (its journal, backwards), inside the timed loop: the counterpart of revm discarding its state diff.
- Each engine runs 5 times, alternating which goes first; each run times enough transactions for about 0.3 s on revm. The table shows the medians.
- The trie rows time the root of N pairs keccak256(i) -> rlp(i + 1) (the shape of a storage trie) against alloy-trie's `HashBuilder` (reth-trie's state-root builder). Both get pre-sorted input, and the roots must match.

## Results

| case | gas | clever-evm | baseline | baseline / clever | |
|---|---:|---:|---:|---:|---|
| fib | 5,121,024 | 1,765.4 us | 2,033.6 us (revm) | 1.15x | **win** |
| arith256 | 4,161,021 | 1,533.4 us | 1,909.5 us (revm) | 1.25x | **win** |
| divmod256 | 4,521,021 | 2,634.2 us | 3,115.6 us (revm) | 1.18x | **win** |
| memory+keccak | 2,401,116 | 2,791.4 us | 3,159.5 us (revm) | 1.13x | **win** |
| storage | 3,762,621 | 578.4 us | 842.9 us (revm) | 1.46x | **win** |
| evm-bench/blake2b_huff | 934,875 | 466.0 us | 571.7 us (revm) | 1.23x | **win** |
| evm-bench/blake2b_shifts | 12,098,401 | 4,479.8 us | 5,809.9 us (revm) | 1.30x | **win** |
| evm-bench/sha1_divs | 3,042,886 | 1,599.8 us | 1,890.7 us (revm) | 1.18x | **win** |
| evm-bench/sha1_shifts | 2,941,073 | 1,407.5 us | 1,730.8 us (revm) | 1.23x | **win** |
| evm-bench/snailtracer | 161,088,532 | 17,109.7 us | 21,052.5 us (revm) | 1.23x | **win** |
| evm-bench/structarray_alloc | 1,758,892 | 327.6 us | 386.5 us (revm) | 1.18x | **win** |
| evm-bench/swap_math | 24,536 | 1.4 us | 1.7 us (revm) | 1.26x | **win** |
| evm-bench/weierstrudel | 631,153 | 840.3 us | 803.2 us (revm) | 0.96x | loss |
| erc20 transfer | 34,276 | 1.1 us | 1.5 us (revm) | 1.41x | **win** |
| uniswap-style swap | 68,219 | 3.9 us | 5.3 us (revm) | 1.36x | **win** |
| sha256 precompile x2000 | 455,012 | 204.4 us | 438.5 us (revm) | 2.14x | **win** |
| ecrecover precompile x200 | 650,060 | 3,214.2 us | 2,968.1 us (revm) | 0.92x | loss |
| keccak256 x20000 (64 B) | 1,621,015 | 2,436.7 us | 2,766.4 us (revm) | 1.14x | **win** |
| mpt root, 100 hashed keys | - | 25.2 us | 21.1 us (alloy-trie 0.9.9) | 0.84x | loss |
| mpt root, 1000 hashed keys | - | 261.0 us | 219.8 us (alloy-trie 0.9.9) | 0.84x | loss |
| mpt root, 10000 hashed keys | - | 2,631.9 us | 2,216.8 us (alloy-trie 0.9.9) | 0.84x | loss |

## Notes

- The kernels (fib, arith256, divmod256, memory+keccak, storage) are hand-assembled loops (bench/programs.py); evm-bench/* are the programs of ipsilon/evm-benchmarks (pinned in deps/evmbench, the last call data of each); erc20 and the swap are bench/sol/Amm.sol (solc 0.8.38 --optimize).
- Every engine function is `@noabort(strict)`: memory-safe and trap-free by construction, with no `unsafe`, and with the same buffers on C, Wasm and RV32IM. Those guarantees cost some speed (bounds that cannot be discharged become branches); the losses above include that cost.
- evmone was not built or measured: revm is the only EVM baseline here.
- The small rows (erc20 transfer, the swap, swap_math: 1 to 6 us) measure per-transaction overhead (validation, warm-up of the precompile addresses, gas purchase and refund, the end-of-transaction work; on our side the rollback too) as much as interpretation.
- Where it loses (M5 Max R2): `ecrecover` (0.92x, narrowed from 0.41x via dedicated 4x64 secp256k1 + GLV + Shamir wNAF + Safegcd; beats libsecp256k1 1.38x on Linux x86_64), `weierstrudel` (0.96x, 4% behind revm), and the MPT trie builder (0.84x vs alloy-trie 0.9.9 HashBuilder on M5 Max; 1.85x-1.87x faster than alloy-trie on Linux x86_64). All other 16 EVM benchmarks beat revm 27.1.0 by 1.13x-2.14x.
- These numbers come from one run on one machine and move by a few percent between runs. Raw medians and every round are in bench/results-2026-11-26-r2-m5max.json (clever-evm 8d8b6b8).
