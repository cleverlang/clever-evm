#!/usr/bin/env python3
"""Measure all nine launch fixtures via the repository's evm2 comparison harness.

Run under tools/heavy.sh with EVM2REF_KECCAK_CACHE=256. First-visit and cold
measurements run in fresh processes, with two-visit admission and forced native
compilation respectively.
Compile timings come from separate runs to keep stderr out of the timed paths.
"""
import argparse
import json
import os
from pathlib import Path
import re
import runpy
import statistics
import subprocess


ROOT = Path(__file__).resolve().parents[1]
BASE = runpy.run_path(str(ROOT / "bench" / "evm2run.py"))
OUT = ROOT / "out"
BENCH = OUT / "bench"
DRIVER = OUT / "test" / "txdriver-jit"
REVM = ROOT / "ref" / "revm" / "target" / "release" / "revmref"
EVM2 = ROOT / "ref" / "evm2" / "evm2ref-stable"
JIT = BENCH / "txbench-jit"
INTERP = BENCH / "txbench"
STAT = re.compile(r"code=(\w+) bytes=(\d+) blocks=(\d+) native=(\d+) compile_ns=(\d+)")


def run(args, text=None, **settings):
    env = os.environ.copy()
    for name in ("CLEVER_JIT_COLD", "CLEVER_JIT_STATS", "CLEVER_JIT_THRESHOLD"):
        env.pop(name, None)
    env.update(settings)
    return subprocess.run(args, input=text, capture_output=True, text=True, check=True, env=env)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--rounds", type=int, default=3)
    ap.add_argument("--only")
    ap.add_argument("--baseline", type=Path, help="previous JIT executable to time in the same run")
    ap.add_argument("--json", type=Path, default=BENCH / "jit-chart.json")
    a = ap.parse_args()
    if a.rounds < 1:
        ap.error("--rounds must be positive")
    chart = set(BASE["CHART"])
    if a.only:
        only = set(a.only.split(","))
        if only - chart:
            ap.error("--only must name launch fixtures")
        chart = only
    rows = []
    print(f"{'fixture':27} {'interp µs':>10} {'warm µs':>10} {'first µs':>10} {'cold µs':>10} "
          f"{'evm2 µs':>10} {'revm µs':>10} {'evm2/JIT':>9} {'revm/JIT':>9}"
          + (f" {'prior µs':>10}" if a.baseline else ""), flush=True)
    for name, line in BASE["fixture_lines"]():
        if name.split("/")[0] not in chart:
            continue
        text = line + "\n"
        expected = run([REVM, "tx"], text).stdout.strip()
        if run([DRIVER], text, CLEVER_JIT_THRESHOLD="1").stdout.strip() != expected:
            raise SystemExit(f"{name}: JIT and revm transaction results disagree")
        if run([EVM2, "tx"], text).stdout.strip() != BASE["head"](expected):
            raise SystemExit(f"{name}: evm2 and revm transaction results disagree")
        path = BENCH / ("jit_" + re.sub(r"[^a-zA-Z0-9]", "_", name) + ".txt")
        path.write_text(text)
        per_tx = float(run([EVM2, "txbench", path, "3"]).stdout.split()[0])
        iters = max(3, int(0.3e9 / max(1.0, per_tx)))
        engines = {
            "interp": ([INTERP, path, str(iters)], {}),
            "warm": ([JIT, path, str(iters)], {"CLEVER_JIT_THRESHOLD": "1"}),
            "first": ([JIT, path, "1"], {"CLEVER_JIT_COLD": "1", "CLEVER_JIT_THRESHOLD": "2"}),
            "cold": ([JIT, path, "1"], {"CLEVER_JIT_COLD": "1"}),
            "evm2": ([EVM2, "txbench", path, str(iters)], {}),
            "revm": ([REVM, "txbench", path, str(iters)], {}),
        }
        if a.baseline:
            engines["baseline"] = ([a.baseline.resolve(), path, str(iters)], {"CLEVER_JIT_THRESHOLD": "1"})
        times = {key: [] for key in engines}
        stats = {}
        for rnd in range(a.rounds):
            keys = list(engines)
            if rnd & 1:
                keys.reverse()
            metadata = set()
            for key in keys:
                cmd, settings = engines[key]
                ns, *result = run(cmd, **settings).stdout.split()
                times[key].append(float(ns))
                metadata.add(tuple(result))
            if len(metadata) != 1:
                raise SystemExit(f"{name}: timed runs disagree {metadata}")
            sample = run([JIT, path, "1"], CLEVER_JIT_COLD="1", CLEVER_JIT_STATS="1")
            for fingerprint, code, blocks, native, ns in STAT.findall(sample.stderr):
                entry = stats.setdefault(fingerprint, {
                    "bytes": int(code), "blocks": int(blocks), "native_bytes": int(native), "samples_ns": [],
                })
                entry["samples_ns"].append(int(ns))
        ns = {key: statistics.median(values) for key, values in times.items()}
        for entry in stats.values():
            entry["median_ns"] = statistics.median(entry["samples_ns"])
        rows.append({"name": name, "iters": iters, "ns": ns, "runs_ns": times, "compile": stats})
        print(f"{name:27} {ns['interp']/1000:10.2f} {ns['warm']/1000:10.2f} "
              f"{ns['first']/1000:10.2f} {ns['cold']/1000:10.2f} "
              f"{ns['evm2']/1000:10.2f} {ns['revm']/1000:10.2f} "
              f"{ns['evm2']/ns['warm']:8.2f}x {ns['revm']/ns['warm']:8.2f}x"
              + (f" {ns['baseline']/1000:10.2f}" if a.baseline else ""), flush=True)
    observed = {row["name"].split("/")[0] for row in rows}
    if observed != chart:
        raise SystemExit(f"missing fixtures: {', '.join(sorted(chart - observed))}")
    for key in ("evm2", "revm"):
        ratio = statistics.geometric_mean(row["ns"][key] / row["ns"]["warm"] for row in rows)
        print(f"{key}/JIT geomean {ratio:.4f}x", flush=True)
    a.json.write_text(json.dumps({
        "evm2_keccak_cache": os.environ.get("EVM2REF_KECCAK_CACHE", "default"),
        "rows": rows,
    }, indent=2) + "\n")


if __name__ == "__main__":
    main()
