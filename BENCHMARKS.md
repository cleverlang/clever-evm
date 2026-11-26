# Benchmarks: clever-evm against revm 27.1.0 and alloy-trie 0.9

20 wins, 0 ties, 1 loss over 21 cases (a win or a loss is a median difference of more than 3%). Measured, not projected; every case is listed, losses included.

## How it was measured

- Machine: Apple M5 Max, one benchmark at a time: under the cross-repository benchmark lock (`clever-benchd`, which waits for a 1-minute load average of 6 or less) and the host lock (`tools/heavy.sh`).
- clever-evm R3, built by the pinned Clever compiler (50296b67): `clever c --require-noabort`, strict translation validation, then `clang -O3 -mcpu=native` (bench/c/txbench.c).
- revm 27.1.0 (`ref/revm`, `--release`, fat LTO, `codegen-units = 1`, `-C target-cpu=native`, blst and c-kzg without `portable`), timing `transact` (execute, return the state diff, commit nothing) against a `CacheDB` holding the prestate.
- Both engines run the same transaction from the same prestate (bench/cases.py), and before any timing the outcome, gas used, output, logs and the whole post-state must be identical (tests/txtest.py's comparison). Every timed run checks gas and status again.
- revm's transaction is built once, outside the timed loop, and cloned per iteration (`transact` takes it by value), as the Clever driver parses its case once.
- clever-evm undoes each transaction with `clever_evm_rollback` (its journal, backwards), inside the timed loop: the counterpart of revm discarding its state diff.
- Each engine runs 5 times, alternating which goes first; each run times enough transactions for about 0.3 s on revm. The table shows the medians.
- The trie rows time the root of N pairs keccak256(i) -> rlp(i + 1) (the shape of a storage trie) against alloy-trie's `HashBuilder` (reth-trie's state-root builder). Both get pre-sorted input, and the roots must match.

## Results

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

## Notes

- The kernels (fib, arith256, divmod256, memory+keccak, storage) are hand-assembled loops (bench/programs.py); evm-bench/* are the programs of ipsilon/evm-benchmarks (pinned in deps/evmbench, the last call data of each); erc20 and the swap are bench/sol/Amm.sol (solc 0.8.38 --optimize).
- Every engine function is `@noabort(strict)`: memory-safe and trap-free by construction, with no `unsafe`, and with the same buffers on C, Wasm and RV32IM. Those guarantees cost some speed (bounds that cannot be discharged become branches); the losses above include that cost.
- evmone was not built or measured: revm is the only EVM baseline here.
- The small rows (erc20 transfer, the swap, swap_math: 1 to 6 us) measure per-transaction overhead (validation, warm-up of the precompile addresses, gas purchase and refund, the end-of-transaction work; on our side the rollback too) as much as interpretation.
- R3 against R2 (same machine): the trie rows went from 0.84x to 1.12x-1.18x by hashing sibling leaves in pairs on `keccakP1600x2` (two Keccak states in the two lanes of one stream of Armv8.2 SHA-3 instructions, which costs about what one state does); weierstrudel from 0.96x to 1.08x by keeping MULMOD's normalized modulus and reciprocal across instructions; ecrecover from 0.92x to 0.95x by the 3M + 4S doubling. The interpreter rows are unchanged within noise: the new compiler alone (50296b67, R2 sources) measured 16 wins / 5 losses, and branch hints in the dispatch loop made it slower (fib 0.90x), so it has none.
- Where it loses: `ecrecover` (0.95x) against revm's libsecp256k1. A profile of one recovery (macOS `sample`, before the R3 doubling): doublings 34%, additions 37%, the square root 11%, the two inversions 8%, the rest of the ladder 7%. Not tried: a wider precomputed table for G (libsecp256k1's is much larger than our w = 9) and table-driven divsteps; by the profile each is worth a few percent at most.
- These numbers come from one run on one machine and move by a few percent between runs. Raw medians and every round are in bench/results-2026-11-26-r3-m5max.json (clever-evm R3).
