#!/usr/bin/env python3
"""Writes BENCHMARKS.md from a bench/txrun.py result file (out/bench/tx_*.json).

    python3 -I bench/write_md.py out/bench/tx_r2.json [COMMIT_MEASURED] > BENCHMARKS.md
"""
import json
import os
import platform
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def sh(*cmd):
    try:
        return subprocess.run(cmd, capture_output=True, text=True).stdout.strip()
    except OSError:
        return "?"


def verdict(x):
    return "**win**" if x > 1.03 else "loss" if x < 0.97 else "tie"


def main():
    rows = json.load(open(sys.argv[1]))
    cpu = sh("sysctl", "-n", "machdep.cpu.brand_string") or platform.processor()
    commit = sys.argv[2] if len(sys.argv) > 2 else sh("git", "-C", ROOT, "rev-parse", "--short", "HEAD")
    pin = open(os.path.join(ROOT, "deps", "clever", "COMMIT")).read().split()[0]
    wins = sum(1 for r in rows if r["speedup"] > 1.03)
    losses = sum(1 for r in rows if r["speedup"] < 0.97)
    ties = len(rows) - wins - losses
    out = []
    out.append("# Benchmarks: clever-evm against revm 27.1.0 and alloy-trie 0.9\n")
    pl = lambda n, w, ws: f"{n} {w if n == 1 else ws}"
    out.append(f"{pl(wins, 'win', 'wins')}, {pl(ties, 'tie', 'ties')}, {pl(losses, 'loss', 'losses')} over {len(rows)} cases (a win or a loss is a median "
               "difference of more than 3%). Measured, not projected; every case is listed, losses included.\n")
    out.append("## How it was measured\n")
    out.append(f"- Machine: {cpu}, one benchmark at a time: under the cross-repository benchmark lock "
               "(`clever-benchd`, which waits for a 1-minute load average of 6 or less) and the host lock "
               "(`tools/heavy.sh`).")
    out.append(f"- clever-evm {commit}, built by the pinned Clever compiler ({pin}): `clever c --require-noabort`, "
               "strict translation validation, then `clang -O3 -mcpu=native` (bench/c/txbench.c).")
    out.append("- revm 27.1.0 (`ref/revm`, `--release`, fat LTO, `codegen-units = 1`, `-C target-cpu=native`, "
               "blst and c-kzg without `portable`), timing `transact` (execute, return the state diff, "
               "commit nothing) against a `CacheDB` holding the prestate.")
    out.append("- Both engines run the same transaction from the same prestate (bench/cases.py), and before "
               "any timing the outcome, gas used, output, logs and the whole post-state must be identical "
               "(tests/txtest.py's comparison). Every timed run checks gas and status again.")
    out.append("- revm's transaction is built once, outside the timed loop, and cloned per iteration "
               "(`transact` takes it by value), as the Clever driver parses its case once.")
    out.append("- clever-evm undoes each transaction with `clever_evm_rollback` (its journal, backwards), "
               "inside the timed loop: the counterpart of revm discarding its state diff.")
    out.append("- Each engine runs 5 times, alternating which goes first; each run times enough "
               "transactions for about 0.3 s on revm. The table shows the medians.")
    out.append("- The trie rows time the root of N pairs keccak256(i) -> rlp(i + 1) (the shape of a "
               "storage trie) against alloy-trie's `HashBuilder` (reth-trie's state-root builder). Both "
               "get pre-sorted input, and the roots must match.\n")
    out.append("## Results\n")
    out.append("| case | gas | clever-evm | baseline | baseline / clever | |")
    out.append("|---|---:|---:|---:|---:|---|")
    for r in rows:
        base = r.get("baseline", "revm")
        g = f"{r['gas']:,}" if r["gas"] else "-"
        out.append(f"| {r['name']} | {g} | {r['clever_ns'] / 1e3:,.1f} us | {r['revm_ns'] / 1e3:,.1f} us ({base}) | "
                   f"{r['speedup']:.2f}x | {verdict(r['speedup'])} |")
    out.append("")
    out.append("## Notes\n")
    out.append("- The kernels (fib, arith256, divmod256, memory+keccak, storage) are hand-assembled loops "
               "(bench/programs.py); evm-bench/* are the programs of ipsilon/evm-benchmarks (pinned in "
               "deps/evmbench, the last call data of each); erc20 and the swap are bench/sol/Amm.sol "
               "(solc 0.8.38 --optimize).")
    out.append("- Every engine function is `@noabort(strict)`: memory-safe and trap-free by construction, "
               "with no `unsafe`, and with the same buffers on C, Wasm and RV32IM. Those guarantees cost "
               "some speed (bounds that cannot be discharged become branches); the losses above include "
               "that cost.")
    out.append("- evmone was not built or measured: revm is the only EVM baseline here.")
    out.append("- The small rows (erc20 transfer, the swap, swap_math: 1 to 6 us) measure per-transaction "
               "overhead (validation, warm-up of the precompile addresses, gas purchase and refund, the "
               "end-of-transaction work; on our side the rollback too) as much as interpretation.")
    out.append("- R3 against R2 (same machine): the trie rows went from 0.84x to 1.12x-1.18x by hashing "
               "sibling leaves in pairs on `keccakP1600x2` (two Keccak states in the two lanes of one stream "
               "of Armv8.2 SHA-3 instructions, which costs about what one state does); weierstrudel from "
               "0.96x to 1.08x by keeping MULMOD's normalized modulus and reciprocal across instructions; "
               "ecrecover from 0.92x to 0.95x by the 3M + 4S doubling. The interpreter rows are unchanged "
               "within noise: the new compiler alone (50296b67, R2 sources) measured 16 wins / 5 losses, "
               "and branch hints in the dispatch loop made it slower (fib 0.90x), so it has none.")
    out.append("- Where it loses: `ecrecover` (0.95x) against revm's libsecp256k1. A profile of one "
               "recovery (macOS `sample`, before the R3 doubling): doublings 34%, additions 37%, the square "
               "root 11%, the two inversions 8%, the rest of the ladder 7%. Not tried: a wider precomputed table for G (libsecp256k1's "
               "is much larger than our w = 9) and table-driven divsteps; by the profile each is worth a "
               "few percent at most.")
    out.append("- These numbers come from one run on one machine and move by a few percent between runs. "
               f"Raw medians and every round are in {os.path.relpath(os.path.abspath(sys.argv[1]), ROOT)} "
               f"(clever-evm {commit}).")
    print("\n".join(out))


if __name__ == "__main__":
    main()
