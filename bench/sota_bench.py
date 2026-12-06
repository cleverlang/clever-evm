#!/usr/bin/env python3
"""100% Honest, Zero-Keccak-Cache Head-to-Head Benchmark Harness on Apple Silicon:
  revm 27.1 | evm2 1.0 (nocache) | Guillotine Tier-1 Interp | Guillotine Tier-2 JIT
  | clever-evm Verified Interp | clever-evm Pure-CleverLang ARM64 JIT

Invariants:
  1. KECCAK CACHE IS 100% OFF ON EVERY ENGINE:
     - evm2ref-nocache is built WITHOUT alloy-primitives/keccak-cache-global
     - Guillotine runs with GUILLOTINE_NO_KECCAK_CACHE=1
     - revm has no Keccak cache
     - clever-evm (interp & JIT) has NO Keccak cache
  2. ZERO-TOLERANCE PARITY: every engine must agree on gas_used & status before timing.
  3. INTERLEAVED ROUNDS: engines alternate order each round; medians and geomean reported.
"""
import argparse
import json
import math
import os
import statistics
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "bench"))
import evm2run  # reuse fixture_lines() and CHART


def run_one(cmd, env=None):
    merged = os.environ.copy()
    if env:
        merged.update(env)
    return subprocess.run(cmd, capture_output=True, text=True, check=True, env=merged).stdout.strip()


def parse_bench_line(line):
    toks = line.split()
    return float(toks[0]), int(toks[1]), toks[2]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--rounds", type=int, default=3)
    ap.add_argument("--only", help="comma-separated fixture names")
    ap.add_argument("--chart", action="store_true", help="9 Paradigm launch chart fixtures")
    ap.add_argument("--clever-interp", default=os.path.join(ROOT, "out", "bench", "txbench"))
    ap.add_argument("--clever-jit", default=os.path.join(ROOT, "out", "bench", "txbench-jit"))
    ap.add_argument("--evm2", default=os.path.join(ROOT, "ref", "evm2-nocache", "target", "release", "evm2ref-nocache"))
    ap.add_argument("--revm", default=os.path.join(ROOT, "ref", "revm", "target", "release", "revmref"))
    ap.add_argument("--guillotine", default=os.path.join(ROOT, "out", "bench", "guillotineref"))
    ap.add_argument("--json", help="write JSON results")
    a = ap.parse_args()

    only = set(a.only.split(",")) if a.only else None
    os.makedirs(os.path.join(ROOT, "out", "bench"), exist_ok=True)

    engines = []
    if os.path.exists(a.revm):
        engines.append(("revm", lambda p, n: [a.revm, "txbench", p, str(n)], {}))
    if os.path.exists(a.evm2):
        engines.append(("evm2", lambda p, n: [a.evm2, "txbench", p, str(n)], {}))
    if os.path.exists(a.guillotine):
        g_env = {"GUILLOTINE_NO_KECCAK_CACHE": "1"}
        engines.append(("guill-int", lambda p, n: [a.guillotine, "interp", p, str(n)], g_env))
        engines.append(("guill-jit", lambda p, n: [a.guillotine, "jit", p, str(n)], g_env))
    if os.path.exists(a.clever_interp):
        engines.append(("clvr-int", lambda p, n: [a.clever_interp, p, str(n)], {}))
    if os.path.exists(a.clever_jit):
        engines.append(("clvr-jit", lambda p, n: [a.clever_jit, p, str(n)], {"CLEVER_JIT_ADMIT": "1"}))

    names = [e[0] for e in engines]
    print("Engines (ALL Keccak Cache OFF):", ", ".join(names), flush=True)
    hdr = f"{'fixture':24s} " + " ".join(f"{n:>10s}" for n in names)
    if "clvr-jit" in names and "guill-jit" in names:
        hdr += f" {'vs_guillJ':>9s}"
    if "clvr-jit" in names and "evm2" in names:
        hdr += f" {'vs_evm2':>8s}"
    if "clvr-jit" in names and "revm" in names:
        hdr += f" {'vs_revm':>8s}"
    print(hdr, flush=True)
    print("-" * len(hdr), flush=True)

    rows = []
    for name, line in evm2run.fixture_lines():
        base = name.split("/")[0]
        if (only and name not in only and base not in only) or (a.chart and base not in evm2run.CHART):
            continue
        path = os.path.join(ROOT, "out", "bench", "sota_" + "".join(c if c.isalnum() else "_" for c in name) + ".txt")
        open(path, "w").write(line + "\n")

        # Calibrate iterations using evm2 (or first engine) to ~0.25s per run
        cal_eng = next((e for e in engines if e[0] == "evm2"), engines[0])
        try:
            cal_ns, cal_gas, cal_st = parse_bench_line(run_one(cal_eng[1](path, 3), cal_eng[2]))
        except subprocess.CalledProcessError as e:
            print(f"{name:24s} SKIP calibration failed: {e.stderr.strip()[:80]}", flush=True)
            continue
        iters = max(3, min(200000, int(0.25e9 / max(cal_ns, 1.0))))

        runs = {k: [] for k in names}
        ok = True
        for rnd in range(a.rounds):
            order = engines if rnd % 2 == 0 else engines[::-1]
            metas = set()
            for k, fn, env in order:
                try:
                    ns, gas, st = parse_bench_line(run_one(fn(path, iters), env))
                except subprocess.CalledProcessError as e:
                    print(f"{name:24s} SKIP {k} failed: {e.stderr.strip()[:80]}", flush=True)
                    ok = False
                    break
                metas.add((gas, st))
                runs[k].append(ns)
            if not ok:
                break
            if len(metas) != 1:
                print(f"{name:24s} PARITY MISMATCH: {metas}", flush=True)
                ok = False
                break
        if not ok:
            continue

        med = {k: statistics.median(runs[k]) for k in names}
        row = {"name": name, "gas": cal_gas, "iters": iters, "ns": med, "runs": runs}
        rows.append(row)

        cells = [f"{med[k]/1e3:9.2f}u" if med[k] < 1e6 else f"{med[k]/1e6:9.2f}m" for k in names]
        line_out = f"{name:24s} " + " ".join(f"{c:>10s}" for c in cells)
        if "clvr-jit" in med and "guill-jit" in med:
            line_out += f" {med['guill-jit']/med['clvr-jit']:8.2f}x"
        if "clvr-jit" in med and "evm2" in med:
            line_out += f" {med['evm2']/med['clvr-jit']:7.2f}x"
        if "clvr-jit" in med and "revm" in med:
            line_out += f" {med['revm']/med['clvr-jit']:7.2f}x"
        print(line_out, flush=True)

    if rows and "clvr-jit" in names:
        print("-" * len(hdr), flush=True)
        for ref in ["revm", "evm2", "guill-int", "guill-jit", "clvr-int"]:
            if ref in names:
                g = math.exp(sum(math.log(r["ns"][ref] / r["ns"]["clvr-jit"]) for r in rows) / len(rows))
                print(f"GEOMEAN clvr-jit vs {ref:10s}: {g:.3f}x  (wins: {sum(r['ns'][ref] > r['ns']['clvr-jit']*1.03 for r in rows)}/{len(rows)})", flush=True)
    if rows and "clvr-int" in names:
        for ref in ["revm", "evm2", "guill-int"]:
            if ref in names:
                g = math.exp(sum(math.log(r["ns"][ref] / r["ns"]["clvr-int"]) for r in rows) / len(rows))
                print(f"GEOMEAN clvr-int vs {ref:10s}: {g:.3f}x  (wins: {sum(r['ns'][ref] > r['ns']['clvr-int']*1.03 for r in rows)}/{len(rows)})", flush=True)

    if a.json:
        json.dump({"engines": names, "rows": rows}, open(a.json, "w"), indent=2)


if __name__ == "__main__":
    main()
