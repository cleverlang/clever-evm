#!/usr/bin/env python3
"""Differential test of the strict RLP decoder and the trie root: clever-evm (tests/c/trie.c)
against alloy-rlp 0.3 and alloy-trie 0.9 (ref/trie).

RLP cases: canonical encodings of random nested items, each also mutated (a byte flipped,
truncated, extended, a length re-encoded in long form, with a leading zero, or a single
byte wrapped as 0x81 b). MPT cases: sets of hashed 32-byte keys (state and storage tries),
RLP-encoded index keys (transaction and receipt tries) and short keys with long shared
prefixes, with values below and above the 32-byte inline-node threshold.

    tests/trietest.py [--n N] [--seed S]       exit 1 on any disagreement
"""
import argparse
import os
import random
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REF = os.path.join(ROOT, "ref", "trie", "target", "release", "trieref")
OURS = os.path.join(ROOT, "out", "test", "trie")


def enc_len(n, base):
    if n < 56:
        return bytes([base + n])
    b = n.to_bytes((n.bit_length() + 7) // 8, "big")
    return bytes([base + 55 + len(b)]) + b


def enc_str(s):
    if len(s) == 1 and s[0] < 0x80:
        return s
    return enc_len(len(s), 0x80) + s


def enc_list(items):
    p = b"".join(items)
    return enc_len(len(p), 0xC0) + p


def rand_item(r, depth=0):
    if depth < 4 and r.random() < 0.35:
        return enc_list([rand_item(r, depth + 1) for _ in range(r.randint(0, 5))])
    n = r.choice([0, 1, 1, 2, 31, 32, 55, 56, 57, r.randint(0, 300)])
    s = bytes(r.getrandbits(8) for _ in range(n))
    if n == 1 and r.random() < 0.5:
        s = bytes([r.randint(0, 0x7F)])
    return enc_str(s)


def mutate(r, b):
    k = r.randint(0, 6)
    if k == 0 and b:
        i = r.randrange(len(b))
        return b[:i] + bytes([r.getrandbits(8)]) + b[i + 1:]
    if k == 1 and b:
        return b[: r.randrange(len(b))]
    if k == 2:
        return b + bytes([r.getrandbits(8)])
    if k == 3:
        # a short payload in long form
        n = r.randint(0, 55)
        return bytes([0xB8, n]) + bytes(n)
    if k == 4:
        # a long length with a leading zero
        n = r.randint(56, 300)
        return bytes([0xB9, 0, n & 0xFF])[: 2] + bytes([0, n]) + bytes(n) if n < 256 else bytes([0xB9, 0, n & 0xFF]) + bytes(n)
    if k == 5:
        return bytes([0x81, r.randint(0, 0x7F)])
    return bytes(r.getrandbits(8) for _ in range(r.randint(0, 8)))


def rlp_cases(r, n):
    out = []
    for _ in range(n):
        b = rand_item(r)
        out.append(b if r.random() < 0.5 else mutate(r, b))
    return [x.hex() or "-" for x in out]


def prefix_free(keys):
    keys = sorted(set(keys))
    out = []
    for i, k in enumerate(keys):
        if i + 1 < len(keys) and keys[i + 1].startswith(k):
            continue
        out.append(k)
    return out


def rlp_int(i):
    return enc_str(i.to_bytes((i.bit_length() + 7) // 8, "big") if i else b"")


def mpt_case(r):
    k = r.random()
    n = r.choice([0, 1, 2, 3, 5, 16, 17, 50, r.randint(1, 300)])
    if k < 0.4:
        keys = [bytes(r.getrandbits(8) for _ in range(32)) for _ in range(n)]
    elif k < 0.6:
        keys = [rlp_int(i) for i in range(n)]
    else:
        base = bytes(r.getrandbits(8) for _ in range(r.randint(0, 6)))
        keys = [base + bytes(r.choice([0, 1, 0x10, 0x11, 0xFF, r.getrandbits(8)]) for _ in range(r.randint(0, 4)))
                for _ in range(n)]
    keys = prefix_free(keys)
    pairs = []
    for key in keys:
        vl = r.choice([1, 2, 5, 30, 31, 32, 33, 70, r.randint(1, 120)])
        pairs.append((key, bytes(r.getrandbits(8) or 1 for _ in range(vl))))
    if not pairs:
        return "-"
    return ",".join(f"{a.hex() or '-'}:{b.hex()}" for a, b in pairs)


def run(cmd, text):
    p = subprocess.run(cmd, input=text, capture_output=True, text=True)
    if p.returncode != 0:
        sys.stderr.write(p.stderr)
        raise SystemExit(f"{cmd} exited {p.returncode}")
    return p.stdout.splitlines()


def compare(name, cases, a, b):
    bad = [(c, x, y) for c, x, y in zip(cases, a, b) if x != y]
    if len(a) != len(cases) or len(b) != len(cases):
        raise SystemExit(f"{name}: line counts {len(cases)} {len(a)} {len(b)}")
    return bad


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--n", type=int, default=20000)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--driver", default=OURS)
    a = ap.parse_args()
    r = random.Random(a.seed)
    rc = rlp_cases(r, a.n)
    t = "\n".join(rc) + "\n"
    bad_r = compare("rlp", rc, run([a.driver, "rlp"], t), run([REF, "rlp"], t))
    ok = sum(1 for x in run([REF, "rlp"], t) if x == "ok")
    mc = [mpt_case(r) for _ in range(max(1, a.n // 10))]
    # an empty key is only legal alone; the generator's empty-key strings are "-" keys
    mc = [c for c in mc if ":-" not in c and not c.startswith("-:") and ",-:" not in c]
    t = "\n".join(mc) + "\n"
    bad_m = compare("mpt", mc, run([a.driver, "mpt"], t), run([REF, "mpt"], t))
    print(f"trietest {os.path.basename(a.driver)} seed {a.seed}: rlp {len(rc)} cases ({ok} canonical), {len(bad_r)} disagreements; "
          f"mpt {len(mc)} tries, {len(bad_m)} disagreements")
    for c, x, y in (bad_r + bad_m)[:5]:
        print(f"case   {c[:300]}\n  clever {x}\n  ref    {y}")
    sys.exit(1 if bad_r or bad_m else 0)


if __name__ == "__main__":
    main()
