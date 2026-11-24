#!/usr/bin/env python3
"""Transaction-level head-to-head: clever-evm (bench/c/txbench.c, the emitted C at -O3
-mcpu=native) against revm 27.1.0 (ref/revm `txbench`, --release, fat LTO,
target-cpu=native). Before timing, every case must give the identical result line on both
engines (outcome, gas, output, logs, whole post-state: tests/txtest.py's format). Each
engine then runs ROUNDS times, alternating which goes first, ITERS transactions per run
(calibrated to about 0.3 s on revm); the medians are reported. Also the trie root of N
hashed keys against alloy-trie's HashBuilder (reth-trie's state-root builder).

    tools/heavy.sh python3 -I bench/txrun.py [--rounds 5] [--only SUBSTRING] [--json OUT]
"""
import argparse
import json
import os
import statistics
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "bench"))
import cases  # noqa: E402

REVM = os.path.join(ROOT, "ref", "revm", "target", "release", "revmref")
TRIE = os.path.join(ROOT, "ref", "trie", "target", "release", "trieref")
CLEVER = os.path.join(ROOT, "out", "bench", "txbench")
CTRIE = os.path.join(ROOT, "out", "test", "trie")
DRIVER = os.path.join(ROOT, "out", "test", "txdriver")


def one(cmd, text=None):
    return subprocess.run(cmd, input=text, capture_output=True, text=True, check=True).stdout.strip()


def timed(a, name, run_c, run_r, calib):
    iters = calib
    tc, tr = [], []
    meta = None
    for rnd in range(a.rounds):
        order = [("c", run_c), ("r", run_r)] if rnd % 2 == 0 else [("r", run_r), ("c", run_c)]
        got = {}
        for k, f in order:
            got[k] = f(iters).split()
        if got["c"][1:] != got["r"][1:]:
            raise SystemExit(f"{name}: timed runs differ: clever {got['c']} revm {got['r']}")
        tc.append(float(got["c"][0]))
        tr.append(float(got["r"][0]))
        meta = got["r"][1:]
    return statistics.median(tc), statistics.median(tr), tc, tr, meta, iters


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--rounds", type=int, default=5)
    ap.add_argument("--only")
    ap.add_argument("--json")
    a = ap.parse_args()
    os.makedirs(os.path.join(ROOT, "out", "bench"), exist_ok=True)
    rows = []
    for name, line in cases.cases():
        if a.only and a.only not in name:
            continue
        x, y = one([DRIVER], line + "\n"), one([REVM, "tx"], line + "\n")
        if x != y:
            print(f"{name}: results differ\n  clever {x[:300]}\n  revm   {y[:300]}")
            sys.exit(1)
        path = os.path.join(ROOT, "out", "bench", "case_" + "".join(c if c.isalnum() else "_" for c in name) + ".txt")
        open(path, "w").write(line + "\n")
        t = float(one([REVM, "txbench", path, "3"]).split()[0])
        iters = max(3, int(0.3e9 / max(t, 1.0)))
        mc, mr, tc, tr, meta, iters = timed(a, name, lambda n: one([CLEVER, path, str(n)]),
                                            lambda n: one([REVM, "txbench", path, str(n)]), iters)
        gas = int(meta[0])
        rows.append({"name": name, "gas": gas, "clever_ns": mc, "revm_ns": mr, "speedup": mr / mc,
                     "clever_runs": tc, "revm_runs": tr, "iters": iters})
        verdict = "win" if mr / mc > 1.03 else "loss" if mr / mc < 0.97 else "tie"
        print(f"{name:28s} gas {gas:>10d}  clever {mc/1e3:11.2f} us  revm {mr/1e3:11.2f} us  "
              f"revm/clever {mr/mc:5.2f}x  {verdict}", flush=True)
    for n in (100, 1000, 10000):
        name = f"mpt root, {n} hashed keys"
        if a.only and a.only not in name:
            continue
        c1, r1 = one([CTRIE, "mptbench", str(n), "3"]).split(), one([TRIE, "mptbench", str(n), "3"]).split()
        if c1[1:] != r1[1:]:
            raise SystemExit(f"{name}: roots differ: clever {c1} alloy {r1}")
        iters = max(3, int(0.3e9 / max(float(r1[0]), 1.0)))
        mc, mr, tc, tr, meta, iters = timed(a, name, lambda k: one([CTRIE, "mptbench", str(n), str(k)]),
                                            lambda k: one([TRIE, "mptbench", str(n), str(k)]), iters)
        rows.append({"name": name, "gas": 0, "clever_ns": mc, "revm_ns": mr, "speedup": mr / mc,
                     "clever_runs": tc, "revm_runs": tr, "iters": iters, "baseline": "alloy-trie 0.9.9"})
        verdict = "win" if mr / mc > 1.03 else "loss" if mr / mc < 0.97 else "tie"
        print(f"{name:28s} {'':14s}  clever {mc/1e3:11.2f} us  alloy {mr/1e3:10.2f} us  "
              f"alloy/clever {mr/mc:5.2f}x  {verdict}", flush=True)
    if a.json:
        json.dump(rows, open(a.json, "w"), indent=1)


if __name__ == "__main__":
    main()
