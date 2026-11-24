#!/usr/bin/env python3
"""Head-to-head timing: clever-evm (bench/c/bench.c over the emitted C) against revm 27.1.0
(ref/revm `bench`). For every program it first checks that both engines give the identical
result line (tests/difftest.py format: class, gas, refund, output, storage, logs), then times
ROUNDS alternating runs of each and reports medians. Run under the host lock:

    tools/heavy.sh python3 -I bench/run.py [--rounds 5] [--iters N] [--only NAME] [--json OUT]
"""
import argparse
import json
import os
import statistics
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "bench"))
from programs import PROGRAMS  # noqa: E402

REVM = os.path.join(ROOT, "ref", "revm", "target", "release", "revmref")
CLEVER = os.path.join(ROOT, "out", "bench", "bench")
DRIVER = os.path.join(ROOT, "out", "test", "driver")


def intrinsic(data):
    return 21000 + sum(4 if b == 0 else 16 for b in data)


def one(cmd, text=None):
    return subprocess.run(cmd, input=text, capture_output=True, text=True, check=True).stdout.strip()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--rounds", type=int, default=5)
    ap.add_argument("--iters", type=int, default=0, help="transactions per timing run (0: auto)")
    ap.add_argument("--only")
    ap.add_argument("--json")
    a = ap.parse_args()
    rows = []
    for name, code, data, st in PROGRAMS:
        if a.only and a.only != name:
            continue
        case = f"{code.hex()} {data.hex() or '-'} {30_000_000 - intrinsic(data)} {st}\n"
        x, y = one([DRIVER], case), one([REVM, "diff"], case)
        if x.split(" #")[0] != y.split(" #")[0]:
            print(f"{name}: results differ\n  clever {x[:200]}\n  revm   {y[:200]}")
            sys.exit(1)
        args = [code.hex(), data.hex() or "-"]
        iters = a.iters
        if iters == 0:
            # aim for about 0.3 s per run on revm
            t = float(one([REVM, "bench"] + args + ["3", st]).split()[0])
            iters = max(3, int(0.3e9 / max(t, 1.0)))
        tc, tr = [], []
        for rnd in range(a.rounds):
            # alternate which engine runs first, so neither always gets the warmer machine
            if rnd % 2 == 0:
                c = one([CLEVER] + args + [str(iters), st]).split()
                r = one([REVM, "bench"] + args + [str(iters), st]).split()
            else:
                r = one([REVM, "bench"] + args + [str(iters), st]).split()
                c = one([CLEVER] + args + [str(iters), st]).split()
            if c[1:] != r[1:]:
                print(f"{name}: bench gas/status differ: clever {c} revm {r}")
                sys.exit(1)
            tc.append(float(c[0]))
            tr.append(float(r[0]))
        mc, mr = statistics.median(tc), statistics.median(tr)
        gas = int(y.split()[1])
        rows.append({"name": name, "gas": gas, "clever_ns": mc, "revm_ns": mr, "speedup": mr / mc,
                     "clever_runs": tc, "revm_runs": tr, "iters": iters})
        verdict = "win" if mr / mc > 1.03 else "loss" if mr / mc < 0.97 else "tie"
        print(f"{name:16s} gas {gas:>9d}  clever {mc/1e3:10.1f} us  revm {mr/1e3:10.1f} us  "
              f"revm/clever {mr/mc:5.2f}x  {verdict}")
    if a.json:
        with open(a.json, "w") as f:
            json.dump(rows, f, indent=1)


if __name__ == "__main__":
    main()
