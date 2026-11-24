#!/usr/bin/env python3
"""Runs the execution-spec-tests state tests (deps/fixtures, tools/fetch_fixtures.sh) through
clever-evm (tests/c/eestdriver.c) and checks each post entry's state root and logs hash, or
that the transaction is rejected when the entry expects an exception.

    tests/eest.py [--fork Cancun|Prague|all] [--only SUBSTRING] [--fails FILE] [--json OUT]

A test is `skip` with a reason when it needs what the engine does not have yet (EIP-7702
authorizations; a precompile other than identity: the engine reports `unsupported`).
Exit 1 when any test fails.
"""
import argparse
import glob
import json
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FIX = os.path.join(ROOT, "deps", "fixtures", "v5.4.0", "fixtures", "state_tests")
DRIVER = os.path.join(ROOT, "out", "test", "eestdriver")
FORKS = {"Cancun": 0, "Prague": 1}
BLOB_FRACTION = {"Cancun": 3338477, "Prague": 5007716}


def h(x):
    """hex without 0x and leading zeros ('-' for empty)"""
    s = x[2:] if x.startswith("0x") else x
    s = s.lstrip("0")
    return s or "0"


def hb(x):
    s = x[2:] if x.startswith("0x") else x
    return s or "-"


def fake_exponential(factor, numerator, denominator):
    i, output, acc = 1, 0, factor * denominator
    while acc > 0:
        output += acc
        acc = (acc * numerator) // (denominator * i)
        i += 1
    return output // denominator


def line_for(t, fork, p):
    env = t["env"]
    excess = int(env.get("currentExcessBlobGas", "0x0"), 16)
    bbf = fake_exponential(1, excess, BLOB_FRACTION[fork])
    e = ",".join([h(env["currentCoinbase"]), h(env["currentGasLimit"]), h(env["currentNumber"]),
                  h(env["currentTimestamp"]), h(env.get("currentRandom", "0x0")), h(env.get("currentBaseFee", "0x0")),
                  f"{bbf:x}"])
    accs = []
    for a, acc in t["pre"].items():
        stg = ".".join(f"{h(k)}:{h(v)}" for k, v in acc.get("storage", {}).items()) or "-"
        accs.append(f"{h(a)},{h(acc['balance'])},{h(acc['nonce'])},{hb(acc['code'])},{stg}")
    tx = t["transaction"]
    ix = p["indexes"]
    txb = p.get("txbytes", "0x")
    first = int(txb[2:4], 16) if len(txb) >= 4 else 0xC0
    ttype = first if first < 0x7F else 0
    to = tx.get("to", "")
    create = 1 if not to else 0
    if "maxFeePerGas" in tx:
        maxfee, prio = tx["maxFeePerGas"], tx["maxPriorityFeePerGas"]
    else:
        maxfee = prio = tx["gasPrice"]
    txs = ",".join([f"{ttype:x}", h(tx["gasLimit"][ix["gas"]]), str(create), h(tx["nonce"]), h(tx["sender"]),
                    h(to) if to else "0", h(tx["value"][ix["value"]]), h(maxfee), h(prio),
                    h(tx.get("maxFeePerBlobGas", "0x0"))])
    data = hb(tx["data"][ix["data"]])
    al = "-"
    als = tx.get("accessLists")
    if als and als[ix["data"]]:
        al = ";".join(f"{h(x['address'])}:{'.'.join(h(k) for k in x['storageKeys']) or '-'}" for x in als[ix["data"]])
    blobs = ".".join(h(b) for b in tx.get("blobVersionedHashes", [])) or "-"
    auths = ";".join(",".join([h(x["chainId"]), h(x["address"]), h(x["nonce"]), h(x.get("yParity", x.get("v", "0x0"))),
                               h(x["r"]), h(x["s"])]) for x in tx.get("authorizationList", [])) or "-"
    return f"{FORKS[fork]}|{e}|{';'.join(accs)}|{txs}|{data}|{al}|{blobs}|{auths}"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--fork", default="all")
    ap.add_argument("--only")
    ap.add_argument("--fails")
    ap.add_argument("--json")
    ap.add_argument("--driver", default=DRIVER)
    a = ap.parse_args()
    forks = list(FORKS) if a.fork == "all" else [a.fork]
    cases = []      # (file, name, fork, index, expect_exception, root, logs, line)
    skips = {}
    for f in sorted(glob.glob(os.path.join(FIX, "**", "*.json"), recursive=True)):
        rel = os.path.relpath(f, FIX)
        if a.only and a.only not in rel:
            continue
        d = json.load(open(f))
        for name, t in d.items():
            for fork in forks:
                for k, p in enumerate(t["post"].get(fork, [])):
                    cases.append((rel, name, fork, k, "expectException" in p, p["hash"], p["logs"],
                                  line_for(t, fork, p)))
    text = "\n".join(c[-1] for c in cases) + "\n"
    out = subprocess.run([a.driver], input=text, capture_output=True, text=True).stdout.splitlines()
    if len(out) != len(cases):
        raise SystemExit(f"driver printed {len(out)} lines for {len(cases)} tests")
    passed, failed, fails = 0, 0, []
    per = {}
    for c, o in zip(cases, out):
        rel, name, fork, k, exc, root, logs, _ = c
        top = rel.split("/")[0] + "/" + rel.split("/")[1]
        st = per.setdefault((fork, top), [0, 0, 0])
        if o == "unsupported":
            skips["precompile"] = skips.get("precompile", 0) + 1
            st[2] += 1
            continue
        f = o.split()
        ok = False
        if f[0] == "host":
            ok = False
        elif exc:
            # rejected, and the state untouched: the fixture's root is the prestate's
            ok = f[0] != "0" and "0x" + f[1] == root
        else:
            ok = f[0] == "0" and "0x" + f[1] == root and "0x" + f[2] == logs
        if ok:
            passed += 1
            st[0] += 1
        else:
            failed += 1
            st[1] += 1
            fails.append(f"{fork} {rel} {name} [{k}] exc={exc} expected {root} {logs} got {o}")
    for (fork, top), (p_, f_, s_) in sorted(per.items()):
        print(f"{fork:7s} {top:40s} pass {p_:5d} fail {f_:5d} skip {s_:5d}")
    print(f"EEST state tests v5.4.0: {passed} pass, {failed} fail, {sum(skips.values())} skip "
          + "(" + ", ".join(f"{k} {v}" for k, v in sorted(skips.items())) + ")")
    if a.fails:
        open(a.fails, "w").write("\n".join(fails) + "\n")
    if a.json:
        json.dump({"pass": passed, "fail": failed, "skip": skips,
                   "per": {f"{k[0]} {k[1]}": v for k, v in per.items()}}, open(a.json, "w"), indent=1)
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
