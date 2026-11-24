#!/usr/bin/env python3
"""Transaction-level differential test: clever-evm (tests/c/txdriver.c) against revm 27.1.0
(ref/revm `tx` mode), comparing the outcome, gas used, output, logs and the whole post-state
(every nonempty account's balance, nonce, code hash and nonzero storage).

Each case is a small world: a funded sender, four contracts whose code mixes the
single-frame grammar of tests/difftest.py with CALL / CALLCODE / DELEGATECALL / STATICCALL
to each other, to themselves, to the identity precompile and to absent accounts, CREATE and
CREATE2 of init code built in memory, SELFDESTRUCT, BALANCE / EXTCODE* / SELFBALANCE and
RETURNDATA*; and one transaction (a call, or a contract creation).

    tests/txtest.py [--n N] [--seed S] [--keep FILE]
"""
import argparse
import os
import random
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tests"))
import difftest as dt  # noqa: E402

REVM = os.path.join(ROOT, "ref", "revm", "target", "release", "revmref")
OURS = os.path.join(ROOT, "out", "test", "txdriver")

SENDER = "20" * 20
CONTRACTS = ["a1" * 20, "b2" * 20, "c3" * 20, "d4" * 20]
ABSENT = ["e5" * 20, "f6" * 20]


def push(v, r=None):
    n = max(1, (v.bit_length() + 7) // 8)
    return [0x5F + n] + list(v.to_bytes(n, "big"))


def addr_choice(r):
    k = r.random()
    if k < 0.6:
        return int(r.choice(CONTRACTS), 16)
    if k < 0.75:
        return int(r.choice(ABSENT), 16)
    if k < 0.85:
        return 4
    if k < 0.9:
        return int(SENDER, 16)
    return r.choice([0, 1 << 159, (1 << 160) - 1])


def init_code(r):
    """Init code returning a small runtime (or reverting, or failing): built from bytes."""
    runtime = dt.gen_program(r)[: r.randint(0, 40)]
    k = r.random()
    if k < 0.08:
        runtime = bytes([0xEF]) + runtime                     # EIP-3541: rejected
    body = []
    # write the runtime at memory 0 with MSTORE8s, then RETURN it
    for i, b in enumerate(runtime):
        body += push(b) + push(i) + [0x53]
    if r.random() < 0.3:
        body += [0x60, 0x01, 0x60, 0x00, 0x55]                  # an SSTORE in the new account
    tail = r.random()
    if tail < 0.8:
        body += push(len(runtime)) + push(0) + [0xF3]
    elif tail < 0.9:
        body += push(len(runtime)) + push(0) + [0xFD]
    else:
        body += [0xFE]
    return bytes(body)


def call_snippet(r):
    out = []
    op = r.choice([0xF1, 0xF1, 0xF1, 0xF2, 0xF4, 0xFA])
    ret_len, ret_off = r.choice([0, 32, 64]), r.choice([0, 32, 96])
    args_len, args_off = r.choice([0, 4, 32, 68]), r.choice([0, 32])
    out += push(ret_len) + push(ret_off) + push(args_len) + push(args_off)
    if op in (0xF1, 0xF2):
        out += push(r.choice([0, 0, 1, 1000, 10 ** 18]))
    out += push(addr_choice(r))
    g = r.random()
    out += [0x5A] if g < 0.4 else push(r.choice([0, 100, 2300, 5000, 50000, 200000, (1 << 256) - 1]))
    out.append(op)
    # inspect the result sometimes
    k = r.random()
    if k < 0.3:
        out += [0x3D]                                           # RETURNDATASIZE
    elif k < 0.5:
        out += push(r.choice([0, 32])) + push(0) + push(r.choice([0, 64])) + [0x3E]
    return out


def create_snippet(r):
    code = init_code(r)
    out = []
    # the init code into memory at 0x100 with MSTORE8s
    for i, b in enumerate(code):
        out += push(b) + push(0x100 + i) + [0x53]
    if r.random() < 0.5:
        out += push(len(code)) + push(0x100) + push(r.choice([0, 0, 1, 10 ** 30])) + [0xF0]
    else:
        out += push(r.getrandbits(r.choice([8, 256]))) + push(len(code)) + push(0x100) + push(r.choice([0, 1])) + [0xF5]
    if r.random() < 0.4:
        # call the new contract
        out += [0x80] + push(0) + [0x90]                         # keep the address
        out += push(0) + push(0) + push(0) + push(0) + push(0) + [0x85, 0x5A, 0xF1, 0x50]
    return out


def account_snippet(r):
    op = r.choice([0x31, 0x3B, 0x3F, 0x47, 0x3C])
    if op == 0x47:
        return [0x47]
    if op == 0x3C:
        return push(32) + push(0) + push(0) + push(addr_choice(r)) + [0x3C]
    return push(addr_choice(r)) + [op]


def contract_code(r, depth=0):
    if r.random() < 0.1:
        return b""
    out = []
    for _ in range(r.randint(1, 8)):
        k = r.random()
        if k < 0.35:
            out += call_snippet(r)
        elif k < 0.5:
            out += create_snippet(r)
        elif k < 0.65:
            out += account_snippet(r)
        elif k < 0.7:
            out += push(addr_choice(r)) + [0xFF]
        else:
            out += list(dt.gen_program(r)[:-2])                   # drop the STOP tail
    tail = r.random()
    if tail < 0.4:
        out += push(32) + push(0) + [0xF3]
    elif tail < 0.5:
        out += push(32) + push(0) + [0xFD]
    out += [0x00]
    return bytes(out)


def gen_case(r):
    accs = [f"{SENDER},{(10 ** 24):x},0,-,-"]
    for a in CONTRACTS:
        code = contract_code(r)
        bal = r.choice([0, 1, 10 ** 18])
        nonce = r.choice([0, 1, 1])
        if not code and bal == 0 and nonce == 0:
            bal = 1                                             # no empty prestate accounts
        st = "-"
        if r.random() < 0.5:
            st = ".".join(f"{k:x}:{r.choice([1, 2, (1 << 256) - 1]):x}" for k in sorted(r.sample(range(6), r.randint(1, 3))))
        accs.append(f"{a},{bal:x},{nonce},{code.hex() or '-'},{st}")
    data = bytes(r.getrandbits(8) for _ in range(r.choice([0, 4, 36, r.randint(0, 80)])))
    gas = r.choice([21000, 60000, 300000, 3000000, r.randint(21000, 200000)])
    if r.random() < 0.12:
        to, data = "-", init_code(r)
        gas = max(gas, 60000)
    else:
        to = r.choice(CONTRACTS + [ABSENT[0], "00" * 19 + "04"])
    value = r.choice([0, 0, 1, 10 ** 18])
    return ";".join(accs) + f"|{SENDER},{to},{value:x},{gas},{data.hex() or '-'}"


def norm(line, case):
    # an invalid transaction: the reason is engine-specific
    if line.startswith("invalid"):
        return "invalid"
    # a successful creation: revm reports the deployed code as the output (not consensus
    # data; the post-state's code hash covers it)
    f = line.split(" ")
    if case.split("|")[1].split(",")[1] == "-" and f[0] == "ok":
        f[2] = "-"
    return " ".join(f)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--n", type=int, default=5000)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--keep")
    ap.add_argument("--driver", default=OURS, help="the C driver, or a .wasm module (run by tests/wasm/txrun.mjs)")
    a = ap.parse_args()
    r = random.Random(a.seed)
    cases = [gen_case(r) for _ in range(a.n)]
    text = "\n".join(cases) + "\n"
    cmd = (["node", "--no-maglev", os.path.join(ROOT, "tests", "wasm", "txrun.mjs"), a.driver]
           if a.driver.endswith(".wasm") else [a.driver])
    ours = dt.run(cmd, text)
    ref = dt.run([REVM, "tx"], text)
    if len(ours) != len(cases) or len(ref) != len(cases):
        raise SystemExit(f"line counts: cases {len(cases)} clever {len(ours)} revm {len(ref)}")
    bad, skipped, classes = [], 0, {}
    for c, x, y in zip(cases, ours, ref):
        if x == "unsupported":
            skipped += 1
            continue
        if norm(x, c) != norm(y, c):
            bad.append((c, x, y))
        cl = norm(y, c).split()[0]
        classes[cl] = classes.get(cl, 0) + 1
    print(f"txtest {os.path.basename(a.driver)} seed {a.seed}: {a.n} transactions, {len(bad)} disagreements, {skipped} unsupported, "
          + ", ".join(f"{k} {v}" for k, v in sorted(classes.items())))
    if a.keep and bad:
        with open(a.keep, "w") as f:
            for c, x, y in bad:
                f.write(f"{c}\n  clever {x}\n  revm   {y}\n")
    for c, x, y in bad[:3]:
        print(f"case   {c[:400]}\n  clever {x[:600]}\n  revm   {y[:600]}")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
