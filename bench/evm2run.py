#!/usr/bin/env python3
"""clever-evm against evm2 1.0.0 (ref/evm2: the interpreter of alloy-rs/evm2, built in its own
workspace with its `bench` profile and -C target-cpu=native), on evm2's own benchmark fixtures
(deps/evm2/data/*.json, the transactions behind the EVM2 launch chart).

Each fixture becomes one case line of tests/txtest.py's format, keeping the fixture's sender, and
the data, gas and value its post entry selects. Before timing:
  - clever-evm and revm 27.1.0 must give the identical result line (outcome, gas, output, logs
    and the whole post-state), as in bench/txrun.py;
  - evm2 must give revm's outcome, gas used, output and logs (evm2ref prints no post-state).
A case that fails a check is listed as not run, with the reason. The block is revmref's
(Cancun unless the line starts `P!`); evm2's own benches use Osaka, which these transactions
do not depend on unless the check above fails.

Then each engine runs ROUNDS times, alternating which goes first, ITERS transactions per run
(calibrated to about 0.3 s on evm2); the medians are reported, revm's too with --revm.

    tools/heavy.sh python3 -I bench/evm2run.py [--rounds 5] [--only NAME,NAME] [--revm] [--json OUT]
        [--evm2 ref/evm2/evm2ref-stable]

evm2's default build caches Keccak-256 results process-wide (alloy-primitives keccak-cache-global,
2^17 entries), so a repeated transaction finds its hashes instead of computing them. Set
EVM2REF_KECCAK_CACHE=256 to time evm2 computing them (a cache too small to hold them); the
JSON records which.
"""
import argparse
import json
import os
import statistics
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REVM = os.path.join(ROOT, "ref", "revm", "target", "release", "revmref")
CLEVER = os.path.join(ROOT, "out", "bench", "txbench")
DRIVER = os.path.join(ROOT, "out", "test", "txdriver")
DATA = os.path.join(ROOT, "deps", "evm2", "data")
# the nine cases of the EVM2 launch chart, then the rest of evm2's transaction fixtures
CHART = ["weth", "fibonacci-calldata", "onchain-lm-v2", "snailtracer", "burntpix", "erc20_transfer",
         "factorial", "curve-stableswap-2pool", "hash_10k"]


def h(x):
    s = x[2:] if x.startswith("0x") else x
    return s.lstrip("0") or "0"


def hb(x):
    s = x[2:] if x.startswith("0x") else x
    return s or "-"


def fixture_lines():
    """(name, line) for every case of every fixture, the chart's first."""
    files = sorted(f[:-5] for f in os.listdir(DATA) if f.endswith(".json"))
    order = [f for f in CHART if f in files] + [f for f in files if f not in CHART]
    for f in order:
        d = json.load(open(os.path.join(DATA, f + ".json")))
        for case, t in d.items():
            name = f if len(d) == 1 else f"{f}/{case}"
            tx = t["transaction"]
            fork, posts = next(iter(t["post"].items()))
            ix = posts[0]["indexes"]
            sender = h(tx["sender"]).rjust(40, "0")
            accs = []
            for a, acc in t["pre"].items():
                stg = ".".join(f"{h(k)}:{h(v)}" for k, v in acc.get("storage", {}).items()) or "-"
                accs.append(f"{h(a).rjust(40, '0')},{h(acc['balance'])},{int(acc['nonce'], 16)},{hb(acc.get('code', ''))},{stg}")
            if not any(x.startswith(sender + ",") for x in accs):
                accs.append(f"{sender},{10 ** 24:x},0,-,-")
            to = "-" if not tx.get("to") else h(tx["to"]).rjust(40, "0")
            value = h(tx.get("value", ["0x0"])[ix.get("value", 0)])
            gas = min(int(tx["gasLimit"][ix.get("gas", 0)], 16), 1 << 36)   # under the block gas limit (2^40)
            data = hb(tx["data"][ix.get("data", 0)])
            prefix = "P!" if fork == "Prague" else ""
            yield name, prefix + ";".join(accs) + f"|{sender},{to},{value},{gas},{data}"


def one(cmd, text=None):
    return subprocess.run(cmd, input=text, capture_output=True, text=True, check=True).stdout.strip()


def head(result_line):
    return result_line.split(" | ")[0]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--rounds", type=int, default=5)
    ap.add_argument("--only")
    ap.add_argument("--chart", action="store_true", help="only the nine cases of the launch chart")
    ap.add_argument("--revm", action="store_true", help="time revm 27.1.0 too")
    ap.add_argument("--evm2", default=os.path.join(ROOT, "ref", "evm2", "evm2ref-stable"))
    ap.add_argument("--json")
    a = ap.parse_args()
    only = set(a.only.split(",")) if a.only else None
    os.makedirs(os.path.join(ROOT, "out", "bench"), exist_ok=True)
    rows, skipped = [], []
    for name, line in fixture_lines():
        base = name.split("/")[0]
        if (only and name not in only and base not in only) or (a.chart and base not in CHART):
            continue
        try:
            x, y, z = one([DRIVER], line + "\n"), one([REVM, "tx"], line + "\n"), one([a.evm2, "tx"], line + "\n")
        except subprocess.CalledProcessError as e:
            skipped.append((name, f"an engine failed: {e.cmd[0]} {e.stderr.strip()[:120]}"))
            print(f"{name:34s} not run: an engine failed ({os.path.basename(e.cmd[0])})", flush=True)
            continue
        if x != y:
            skipped.append((name, f"clever/revm differ: {x[:160]} || {y[:160]}"))
            print(f"{name:34s} not run: clever-evm and revm differ\n    clever {x[:200]}\n    revm   {y[:200]}", flush=True)
            continue
        if head(y) != z:
            skipped.append((name, f"evm2/revm differ: {z[:160]} || {head(y)[:160]}"))
            print(f"{name:34s} not run: evm2 and revm differ\n    evm2 {z[:200]}\n    revm {head(y)[:200]}", flush=True)
            continue
        path = os.path.join(ROOT, "out", "bench", "e2_" + "".join(c if c.isalnum() else "_" for c in name) + ".txt")
        open(path, "w").write(line + "\n")
        t = float(one([a.evm2, "txbench", path, "3"]).split()[0])
        iters = max(3, int(0.3e9 / max(t, 1.0)))
        engines = [("c", [CLEVER, path]), ("e", [a.evm2, "txbench", path])]
        if a.revm:
            engines.append(("r", [REVM, "txbench", path]))
        runs = {k: [] for k, _ in engines}
        meta = None
        for rnd in range(a.rounds):
            order = engines if rnd % 2 == 0 else engines[::-1]
            got = {k: one(cmd + [str(iters)]).split() for k, cmd in order}
            metas = {k: tuple(v[1:]) for k, v in got.items()}
            if len(set(metas.values())) != 1:
                raise SystemExit(f"{name}: timed runs differ: {metas}")
            meta = got["e"][1:]
            for k, v in got.items():
                runs[k].append(float(v[0]))
        med = {k: statistics.median(v) for k, v in runs.items()}
        ratio = med["e"] / med["c"]
        verdict = "win" if ratio > 1.03 else "loss" if ratio < 0.97 else "tie"
        row = {"name": name, "gas": int(meta[0]), "status": meta[1], "clever_ns": med["c"], "evm2_ns": med["e"],
               "evm2_over_clever": ratio, "verdict": verdict, "clever_runs": runs["c"], "evm2_runs": runs["e"], "iters": iters}
        extra = ""
        if a.revm:
            row.update(revm_ns=med["r"], revm_runs=runs["r"])
            extra = f"  revm {med['r']/1e3:11.2f} us"
        rows.append(row)
        print(f"{name:34s} gas {int(meta[0]):>10d}  clever {med['c']/1e3:11.2f} us  evm2 {med['e']/1e3:11.2f} us{extra}  "
              f"evm2/clever {ratio:5.2f}x  {verdict}", flush=True)
    w = sum(r["verdict"] == "win" for r in rows); l = sum(r["verdict"] == "loss" for r in rows)
    print(f"\n{w} wins, {len(rows) - w - l} ties, {l} losses over {len(rows)} cases; {len(skipped)} not run")
    if a.json:
        json.dump({"rows": rows, "not_run": skipped, "evm2": os.path.basename(a.evm2),
                   "evm2_keccak_cache": os.environ.get("EVM2REF_KECCAK_CACHE") or "default (2^17)"}, open(a.json, "w"), indent=1)


if __name__ == "__main__":
    main()
