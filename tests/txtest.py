#!/usr/bin/env python3
"""Transaction-level differential test: clever-evm (tests/c/txdriver.c) against revm 27.1.0
(ref/revm `tx` mode), comparing the outcome, gas used, output, logs and the whole post-state
(every nonempty account's balance, nonce, code hash and nonzero storage).

Each case is a small world: a funded sender, four contracts whose code mixes the
single-frame grammar of tests/difftest.py with CALL / CALLCODE / DELEGATECALL / STATICCALL
to each other, to themselves, to the identity precompile and to absent accounts, CREATE and
CREATE2 of init code built in memory, SELFDESTRUCT, BALANCE / EXTCODE* / SELFBALANCE and
RETURNDATA*; and one transaction (a call, or a contract creation).

    tests/txtest.py [--n N] [--seed S] [--keep FILE] [--fork cancun|prague] [--multi N] [--fused]
"""
import argparse
import os
import random
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tests"))
import difftest as dt  # noqa: E402
import blsgen  # noqa: E402

PRAGUE = False     # set by --fork prague: the EIP-2537 precompiles join the targets

REVM = os.path.join(ROOT, "ref", "revm", "target", "release", "revmref")
OURS = os.path.join(ROOT, "out", "test", "txdriver")

SENDER = "20" * 20
MULTI = 1          # set by --multi N: up to N transactions in a row on the same state
FUSED = False      # set by --fused: most code is tests/difftest.py's gen_fused (Tier-1 fusions)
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


# ---- precompile inputs: random bytes, and structured ones that reach the deep paths ----

BN_P = 21888242871839275222246405745257275088696311157297823662689037894645226208583
G2_GEN = [11559732032986387107991004021392285783925812861821192530917403151452391805634,
          10857046999023057135944570762232829481370756359578518086990519993285655852781,
          4082367875863433681332203403145435568316851327593401208105741076214120093531,
          8495653923123431417604973247489272438418190587263600148770280649306958101930]


def bn_add(a, b):
    if a is None:
        return b
    if b is None:
        return a
    (x1, y1), (x2, y2) = a, b
    if x1 == x2 and (y1 + y2) % BN_P == 0:
        return None
    if a == b:
        lam = 3 * x1 * x1 * pow(2 * y1, -1, BN_P) % BN_P
    else:
        lam = (y2 - y1) * pow(x2 - x1, -1, BN_P) % BN_P
    x3 = (lam * lam - x1 - x2) % BN_P
    return (x3, (lam * (x1 - x3) - y1) % BN_P)


def bn_mul(k, pt):
    acc = None
    while k:
        if k & 1:
            acc = bn_add(acc, pt)
        pt = bn_add(pt, pt)
        k >>= 1
    return acc


def enc_g1(pt):
    return (0, 0) if pt is None else pt


def precompile_input(r, a):
    w = lambda v: v.to_bytes(32, "big")
    if a >= 0x0b:
        return blsgen.bls_input(r, a)
    k = r.random()
    if k < 0.25:
        return bytes(r.getrandbits(8) for _ in range(r.choice([0, 1, 31, 32, 64, 96, 128, 160, 192, 213, r.randint(0, 300)])))
    if a == 1:
        h = 0x18c547e4f7b0f325ad1e56f57e26c745b09a3e503d86e00e5255ff7f715d3d1c
        rr = 0x73b1693892219d736caba55bdb67216e485557ea6b6af75f37096c9aa6a5a75f
        ss = 0xeeb940b1d03b21e36b0e47e79769f095fe2ab855bd91e3a38756b7d75a9c4549
        v = r.choice([27, 28, 29, 0, 27 + (1 << 200)])
        if r.random() < 0.3:
            rr ^= 1 << r.randint(0, 255)
        return w(h) + w(v) + w(rr) + w(ss)
    if a == 5:
        bl, el, ml = r.choice([0, 1, 32, 64]), r.choice([0, 1, 32, 33, 64]), r.choice([0, 1, 32, 64, 65])
        body = bytes(r.getrandbits(8) for _ in range(bl + el + ml))
        return w(bl) + w(el) + w(ml) + body
    if a in (6, 7, 8):
        g = (1, 2)
        p1 = enc_g1(bn_mul(r.randint(0, 50), g))
        if r.random() < 0.15:
            p1 = (p1[0], (p1[1] + 1) % BN_P)                  # off the curve
        if a == 6:
            p2 = enc_g1(bn_mul(r.randint(0, 50), g))
            return w(p1[0]) + w(p1[1]) + w(p2[0]) + w(p2[1])
        if a == 7:
            return w(p1[0]) + w(p1[1]) + w(r.choice([0, 1, 2, r.getrandbits(256)]))
        # pairing: e(k1 G1, G2) e(-k1 G1, G2) = 1, or a random combination
        out = b""
        for _ in range(r.randint(0, 3)):
            k1 = r.randint(1, 20)
            pa, pb = bn_mul(k1, g), bn_mul(k1, g)
            pb = (pb[0], (-pb[1]) % BN_P)
            if r.random() < 0.3:
                pb = enc_g1(bn_mul(r.randint(1, 20), g))
            g2 = b"".join(w(c) for c in G2_GEN)
            if r.random() < 0.1:
                g2 = w(G2_GEN[0]) + w(G2_GEN[1]) + w(G2_GEN[2]) + w((G2_GEN[3] + 1) % BN_P)
            out += w(pa[0]) + w(pa[1]) + g2 + w(pb[0]) + w(pb[1]) + g2
        return out
    if a == 10:
        # a well-formed point-evaluation input with a random (almost always wrong) proof
        return bytes([1]) + bytes(r.getrandbits(8) for _ in range(31)) + w(r.getrandbits(250)) + w(r.getrandbits(250)) \
            + bytes([0xc0]) + bytes(47) + bytes([0xc0]) + bytes(47)
    if a == 9:
        rounds = r.choice([0, 1, 12, 13])
        return rounds.to_bytes(4, "big") + bytes(r.getrandbits(8) for _ in range(208)) + bytes([r.choice([0, 1, 1, 2])])
    return bytes(r.getrandbits(8) for _ in range(r.choice([0, 32, 64, 100])))


def precompile_addrs():
    return list(range(1, 11)) + (list(range(0x0b, 0x12)) * 2 if PRAGUE else [])


def precompile_snippet(r):
    a = r.choice(precompile_addrs())
    data = precompile_input(r, a)
    out = []
    for i in range(0, len(data), 32):
        chunk = data[i:i + 32]
        if len(chunk) < 32:
            for j, b in enumerate(chunk):
                out += push(b) + push(0x200 + i + j) + [0x53]
        else:
            out += push(int.from_bytes(chunk, "big")) + push(0x200 + i) + [0x52]
    ret_len = r.choice([0, 32, 64, 128, 256])
    out += push(ret_len) + push(0x100) + push(len(data)) + push(0x200)
    op = r.choice([0xFA, 0xF1])
    if op == 0xF1:
        out += push(r.choice([0, 0, 1]))
    out += push(a)
    out += [0x5A] if r.random() < 0.7 else push(r.choice([100, 3000, 60000, 200000]))
    out.append(op)
    # make the outcome observable in the post-state: success, return data size and the
    # hash of the output and of the whole return data go to storage
    slot = 0x40 + a
    out += push(slot) + [0x55]                                      # success -> slot
    out += [0x3D] + push(slot + 0x10) + [0x55]                      # RETURNDATASIZE -> slot + 16
    out += push(ret_len) + push(0x100) + [0x20] + push(slot + 0x20) + [0x55]
    out += [0x3D] + push(0) + push(0x400) + [0x3E]                  # RETURNDATACOPY all of it
    out += [0x3D] + push(0x400) + [0x20] + push(slot + 0x30) + [0x55]
    return out


def sstore_then_revert(r):
    # store in this frame, then call a contract that stores and reverts (or not)
    out = push(r.randint(1, 9)) + push(r.randint(0, 3)) + [0x55]
    out += push(0) + push(0) + push(0) + push(0) + push(0) + push(int(r.choice(CONTRACTS), 16)) + [0x5A, 0xF1]
    return out


def contract_code(r, depth=0):
    if r.random() < 0.1:
        return b""
    out = []
    for _ in range(r.randint(1, 8)):
        k = r.random()
        if FUSED and k < 0.6:
            out += list(dt.gen_fused(r, len(out), r.random() < 0.3)[:-1])   # drop the STOP tail
        elif k < 0.35:
            out += call_snippet(r)
        elif k < 0.5:
            out += create_snippet(r)
        elif k < 0.65:
            out += account_snippet(r)
        elif k < 0.7:
            out += push(addr_choice(r)) + [0xFF]
        elif k < 0.8:
            out += precompile_snippet(r)
        elif k < 0.85:
            out += sstore_then_revert(r)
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
    if r.random() < 0.2:
        # a precompile called directly: its output and gas are the transaction's
        a = r.choice(precompile_addrs())
        data = precompile_input(r, a)
        to = f"{a:040x}"
        gas = r.choice([21000 + 16 * len(data) + 3000, 60000, 200000, 1000000])
    elif r.random() < 0.12:
        to, data = "-", init_code(r)
        gas = max(gas, 60000)
    else:
        to = r.choice(CONTRACTS + [ABSENT[0], "00" * 19 + "04"])
    value = r.choice([0, 0, 1, 10 ** 18])
    line = ";".join(accs) + f"|{SENDER},{to},{value:x},{gas},{data.hex() or '-'}"
    for _ in range(MULTI - 1 if MULTI > 1 else 0):
        if r.random() < 0.6:
            to2 = r.choice(CONTRACTS + [ABSENT[0]])
            d2 = bytes(r.getrandbits(8) for _ in range(r.choice([0, 4, 36])))
            line += f"|{SENDER},{to2},{r.choice([0, 1]):x},{r.choice([60000, 300000, 3000000])},{d2.hex() or '-'}"
    return ("P!" if PRAGUE else "") + line


def norm(line, case):
    # an invalid transaction: the reason is engine-specific
    if line.startswith("invalid"):
        return "invalid"
    # a successful creation: revm reports the deployed code as the output (not consensus
    # data; the post-state's code hash covers it)
    body = case[2:] if case.startswith("P!") else case
    txs = body.split("|")[1:]
    head, sep, post = line.partition(" | ")
    heads = head.split(" ; ")
    for i, h in enumerate(heads):
        f = h.split(" ")
        if i < len(txs) and txs[i].split(",")[1] == "-" and f[0] == "ok":
            f[2] = "-"
        heads[i] = " ".join(f)
    return " ; ".join(heads) + sep + post


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--n", type=int, default=5000)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--keep")
    ap.add_argument("--driver", default=OURS, help="the C driver, or a .wasm module (run by tests/wasm/txrun.mjs)")
    ap.add_argument("--fork", default="cancun", choices=["cancun", "prague"])
    ap.add_argument("--multi", type=int, default=1)
    ap.add_argument("--fused", action="store_true", help="code mostly of the runs Tier 1 fuses")
    a = ap.parse_args()
    global PRAGUE, MULTI, FUSED
    FUSED = a.fused
    PRAGUE = a.fork == "prague"
    MULTI = a.multi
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
    print(f"txtest {os.path.basename(a.driver)} {a.fork}{' x' + str(a.multi) if a.multi > 1 else ''} seed {a.seed}: {a.n} transactions, {len(bad)} disagreements, {skipped} unsupported, "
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
