#!/usr/bin/env python3
"""100% Honest, Zero-Keccak-Cache Head-to-Head Benchmark Harness on Apple Silicon:
  revm 27.1 | evm2 1.0 (nocache) | evm2 LLVM JIT (nocache) | Guillotine Tier-1 Interp
  | Guillotine Tier-2 JIT | clever-evm Verified Interp | clever-evm Pure-CleverLang ARM64 JIT

Invariants:
  1. KECCAK CACHE IS 100% OFF ON EVERY ENGINE:
     - evm2ref-nocache and evm2ref-jit-nocache are built WITHOUT alloy-primitives/keccak-cache-global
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


def write_kf_workload(name, line, out_json):
    fork = "CANCUN"
    s = line.strip()
    if s.startswith("P!"):
        fork = "PRAGUE"
        s = s[2:]
    accs_str, tx_str = s.split("|", 1)
    accounts = []
    for part in accs_str.split(";"):
        if not part:
            continue
        addr, bal, nonce, code, stg = part.split(",")
        storage = []
        if stg != "-":
            for kv in stg.split("."):
                k, v = kv.split(":")
                storage.append(["0x" + k, "0x" + v])
        accounts.append({
            "address": "0x" + addr,
            "balance": "0x" + bal,
            "nonce": int(nonce),
            "code": "0x" if code == "-" else "0x" + code,
            "storage": storage,
        })
    sender, to, val, gas_limit, data = tx_str.split(",")
    doc = {
        "name": name,
        "hardfork": fork,
        "block": {
            "number": hex(19000000),
            "timestamp": hex(1710000000),
            "coinbase": "0x" + "30" * 20,
            "basefee": hex(7),
            "prevrandao": "0x" + "55" * 32,
            "gas_limit": hex(1 << 40),
            "chain_id": hex(1),
        },
        "accounts": accounts,
        "tx": {
            "caller": "0x" + sender,
            "to": "0x" if to == "-" else "0x" + to,
            "value": "0x" + val,
            "input": "0x" if data == "-" else "0x" + data,
            "gas_limit": hex(int(gas_limit)),
            "gas_price": hex(10),
            "nonce": 0,
        },
    }
    with open(out_json, "w") as f:
        json.dump(doc, f)


def parse_kf_json(out_str):
    d = json.loads(out_str)
    st = "ok" if d.get("success") else "fail"
    ns = float(d["stats"]["median_ns"]) if "stats" in d else float(d["median_ns"])
    return ns, int(d["gas_used"]), st


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--rounds", type=int, default=3)
    ap.add_argument("--only", help="comma-separated fixture names")
    ap.add_argument("--chart", action="store_true", help="9 Paradigm launch chart fixtures")
    ap.add_argument("--fixture-dir", default=os.path.join(ROOT, "out", "bench"),
                    help="directory for generated transaction fixtures")
    ap.add_argument("--clever-interp", default=os.path.join(ROOT, "out", "bench", "txbench"))
    ap.add_argument("--clever-jit", default=os.path.join(ROOT, "out", "bench", "txbench-jit"))
    ap.add_argument("--baseline", help="previous Clever JIT binary to time in the same rounds")
    ap.add_argument("--evm2", default=os.path.join(ROOT, "ref", "evm2-nocache", "target", "release", "evm2ref-nocache"))
    ap.add_argument("--evm2-jit", default=os.path.join(ROOT, "ref", "evm2-jit-nocache", "target", "release", "evm2ref-jit-nocache"),
                    help="evm2's LLVM JIT driver (ref/evm2-jit-nocache): all code the transaction runs compiled before the warm-up")
    ap.add_argument("--evm2-jit-interp", action="store_true",
                    help="also time the evm2-jit binary with EVM2JIT_INTERP=1 (its own interpreter, same build) as evm2m-int")
    ap.add_argument("--evm2-jit-prestate-only", action="store_true",
                    help="also time evm2-jit compiling only the prestate's code (evm2's own bench scope) as evm2-jitP")
    ap.add_argument("--revm", default=os.path.join(ROOT, "ref", "revm", "target", "release", "revmref"))
    ap.add_argument("--guillotine", default=os.path.join(ROOT, "out", "bench", "guillotineref"))
    ap.add_argument("--kingfisher", default=os.environ.get("KINGFISHER_BIN", os.path.join(ROOT, "deps", "needlefish", "zig-out", "bin", "evm-compare")))
    ap.add_argument("--json", help="write JSON results")
    a = ap.parse_args()
    if a.baseline and not os.path.isfile(a.baseline):
        ap.error(f"baseline binary missing: {a.baseline}")

    only = set(a.only.split(",")) if a.only else None
    os.makedirs(a.fixture_dir, exist_ok=True)

    engines = []
    if os.path.exists(a.revm):
        engines.append(("revm", lambda p, n, jp: [a.revm, "txbench", p, str(n)], {}, parse_bench_line))
    if os.path.exists(a.evm2):
        engines.append(("evm2", lambda p, n, jp: [a.evm2, "txbench", p, str(n)], {}, parse_bench_line))
    if os.path.exists(a.evm2_jit):
        if a.evm2_jit_interp:
            engines.append(("evm2m-int", lambda p, n, jp: [a.evm2_jit, "txbench", p, str(n)], {"EVM2JIT_INTERP": "1"}, parse_bench_line))
        # every code the transaction runs is compiled before the warm-up: the prestate's (as evm2's
        # own JIT bench) and the code it creates (as clvr-jit's CLEVER_JIT_THRESHOLD=1 compiles
        # whatever runs); --evm2-jit-prestate-only adds evm2's bench scope alone as evm2-jitP
        engines.append(("evm2-jit", lambda p, n, jp: [a.evm2_jit, "txbench", p, str(n)], {"EVM2JIT_INTERP": "0", "EVM2JIT_COMPILE": "all+executed"}, parse_bench_line))
        if a.evm2_jit_prestate_only:
            engines.append(("evm2-jitP", lambda p, n, jp: [a.evm2_jit, "txbench", p, str(n)], {"EVM2JIT_INTERP": "0", "EVM2JIT_COMPILE": "all"}, parse_bench_line))
    if os.path.exists(a.guillotine):
        g_env = {"GUILLOTINE_NO_KECCAK_CACHE": "1"}
        engines.append(("guill-int", lambda p, n, jp: [a.guillotine, "interp", p, str(n)], g_env, parse_bench_line))
        engines.append(("guill-jit", lambda p, n, jp: [a.guillotine, "jit", p, str(n)], g_env, parse_bench_line))
    if os.path.exists(a.kingfisher):
        engines.append(("kf-int", lambda p, n, jp: [a.kingfisher, "--workload", jp, "--engine", "kingfisher", "--mode", "warm", "--warmup", "10", "--min-samples", "5", "--max-samples", "200", "--target-ms", "250"], {}, parse_kf_json))
        engines.append(("kf-jit", lambda p, n, jp: [a.kingfisher, "--workload", jp, "--engine", "kingfisher-jit", "--mode", "jit", "--warmup", "10", "--min-samples", "5", "--max-samples", "200", "--target-ms", "250"], {}, parse_kf_json))
    if os.path.exists(a.clever_interp):
        engines.append(("clvr-int", lambda p, n, jp: [a.clever_interp, p, str(n)], {}, parse_bench_line))
    if os.path.exists(a.clever_jit):
        engines.append(("clvr-jit", lambda p, n, jp: [a.clever_jit, p, str(n)], {"CLEVER_JIT_THRESHOLD": "1"}, parse_bench_line))
    if a.baseline:
        engines.append(("baseline", lambda p, n, jp: [os.path.abspath(a.baseline), p, str(n)], {"CLEVER_JIT_THRESHOLD": "1"}, parse_bench_line))

    names = [e[0] for e in engines]
    print("Engines (ALL Keccak Cache OFF):", ", ".join(names), flush=True)
    hdr = f"{'fixture':24s} " + " ".join(f"{n:>10s}" for n in names)
    if "clvr-jit" in names and "kf-jit" in names:
        hdr += f" {'vs_kfJ':>8s}"
    if "clvr-jit" in names and "guill-jit" in names:
        hdr += f" {'vs_guillJ':>9s}"
    if "clvr-jit" in names and "evm2" in names:
        hdr += f" {'vs_evm2':>8s}"
    if "clvr-jit" in names and "evm2-jit" in names:
        hdr += f" {'vs_evm2J':>8s}"
    if "clvr-jit" in names and "revm" in names:
        hdr += f" {'vs_revm':>8s}"
    if "clvr-jit" in names and "baseline" in names:
        hdr += f" {'vs_base':>8s}"
    print(hdr, flush=True)
    print("-" * len(hdr), flush=True)

    rows = []
    for name, line in evm2run.fixture_lines():
        base = name.split("/")[0]
        if (only and name not in only and base not in only) or (a.chart and base not in evm2run.CHART):
            continue
        slug = "".join(c if c.isalnum() else "_" for c in name)
        path = os.path.join(a.fixture_dir, "sota_" + slug + ".txt")
        jpath = os.path.join(a.fixture_dir, "sota_" + slug + ".json")
        open(path, "w").write(line + "\n")
        if os.path.exists(a.kingfisher):
            write_kf_workload(name, line, jpath)

        # Calibrate iterations using evm2 (or first engine) to ~0.25s per run
        cal_eng = next((e for e in engines if e[0] == "evm2"), engines[0])
        try:
            cal_ns, cal_gas, cal_st = cal_eng[3](run_one(cal_eng[1](path, 3, jpath), cal_eng[2]))
        except subprocess.CalledProcessError as e:
            print(f"{name:24s} SKIP calibration failed: {e.stderr.strip()[:80]}", flush=True)
            continue
        iters = max(3, min(200000, int(0.25e9 / max(cal_ns, 1.0))))

        runs = {k: [] for k in names}
        ok = True
        for rnd in range(a.rounds):
            order = engines if rnd % 2 == 0 else engines[::-1]
            metas = set()
            for k, fn, env, parser in order:
                try:
                    ns, gas, st = parser(run_one(fn(path, iters, jpath), env))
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
        if "clvr-jit" in med and "kf-jit" in med:
            line_out += f" {med['kf-jit']/med['clvr-jit']:7.2f}x"
        if "clvr-jit" in med and "guill-jit" in med:
            line_out += f" {med['guill-jit']/med['clvr-jit']:8.2f}x"
        if "clvr-jit" in med and "evm2" in med:
            line_out += f" {med['evm2']/med['clvr-jit']:7.2f}x"
        if "clvr-jit" in med and "evm2-jit" in med:
            line_out += f" {med['evm2-jit']/med['clvr-jit']:7.2f}x"
        if "clvr-jit" in med and "revm" in med:
            line_out += f" {med['revm']/med['clvr-jit']:7.2f}x"
        if "clvr-jit" in med and "baseline" in med:
            line_out += f" {med['baseline']/med['clvr-jit']:7.2f}x"
        print(line_out, flush=True)

    if rows and "clvr-jit" in names:
        print("-" * len(hdr), flush=True)
        for ref in ["revm", "evm2", "evm2m-int", "guill-int", "kf-int", "guill-jit", "kf-jit", "evm2-jit", "evm2-jitP", "clvr-int", "baseline"]:
            if ref in names:
                g = math.exp(sum(math.log(r["ns"][ref] / r["ns"]["clvr-jit"]) for r in rows) / len(rows))
                print(f"GEOMEAN clvr-jit vs {ref:10s}: {g:.3f}x  (wins: {sum(r['ns'][ref] > r['ns']['clvr-jit']*1.03 for r in rows)}/{len(rows)})", flush=True)
    if rows and "evm2-jit" in names:
        for ref in ["revm", "evm2", "evm2m-int"]:
            if ref in names:
                g = math.exp(sum(math.log(r["ns"][ref] / r["ns"]["evm2-jit"]) for r in rows) / len(rows))
                print(f"GEOMEAN evm2-jit vs {ref:10s}: {g:.3f}x  (wins: {sum(r['ns'][ref] > r['ns']['evm2-jit']*1.03 for r in rows)}/{len(rows)})", flush=True)
    if rows and "clvr-int" in names:
        for ref in ["revm", "evm2", "guill-int", "kf-int"]:
            if ref in names:
                g = math.exp(sum(math.log(r["ns"][ref] / r["ns"]["clvr-int"]) for r in rows) / len(rows))
                print(f"GEOMEAN clvr-int vs {ref:10s}: {g:.3f}x  (wins: {sum(r['ns'][ref] > r['ns']['clvr-int']*1.03 for r in rows)}/{len(rows)})", flush=True)

    if a.json:
        json.dump({"engines": names, "rows": rows}, open(a.json, "w"), indent=2)


if __name__ == "__main__":
    main()
