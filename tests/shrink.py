#!/usr/bin/env python3
"""Shrinks a disagreeing transaction case of tests/txtest.py: drops accounts' code, storage
and byte chunks of code and call data while clever-evm and revm still disagree.

    tests/shrink.py CASE_LINE_FILE        prints the smallest case found and both results
"""
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tests"))
import txtest  # noqa: E402


def results(case):
    a = subprocess.run([txtest.OURS], input=case + "\n", capture_output=True, text=True).stdout.strip()
    b = subprocess.run([txtest.REVM, "tx"], input=case + "\n", capture_output=True, text=True).stdout.strip()
    return a, b


def bad(case):
    a, b = results(case)
    return a != "unsupported" and txtest.norm(a, case) != txtest.norm(b, case)


def split(case):
    accs, tx = case.split("|")
    return [a.split(",") for a in accs.split(";")], tx.split(",")


def join(accs, tx):
    return ";".join(",".join(a) for a in accs) + "|" + ",".join(tx)


def shrink_hex(get, put, case):
    """ddmin over the bytes of one hex field."""
    h = get(case)
    if h == "-":
        return case
    b = bytes.fromhex(h)
    n = 2
    while len(b) >= 1:
        chunk = max(1, len(b) // n)
        done = False
        for i in range(0, len(b), chunk):
            nb = b[:i] + b[i + chunk:]
            c2 = put(case, nb.hex() or "-")
            if bad(c2):
                b, case, done = nb, c2, True
                n = max(n - 1, 2)
                break
        if not done:
            if chunk == 1:
                break
            n = min(len(b), n * 2)
    return case


def main():
    case = open(sys.argv[1]).read().split("\n")[0].strip()
    assert bad(case), "the case agrees"
    accs, tx = split(case)
    # drop whole accounts' code and storage first
    for i in range(1, len(accs)):
        for field, empty in ((3, "-"), (4, "-")):
            a2, t2 = split(case)
            a2[i][field] = empty
            c2 = join(a2, t2)
            if bad(c2):
                case = c2
    for i in range(1, len(accs)):
        def get(c, i=i):
            return split(c)[0][i][3]

        def put(c, h, i=i):
            a2, t2 = split(c)
            a2[i][3] = h
            return join(a2, t2)
        case = shrink_hex(get, put, case)

    def getd(c):
        return split(c)[1][4]

    def putd(c, h):
        a2, t2 = split(c)
        t2[4] = h
        return join(a2, t2)
    case = shrink_hex(getd, putd, case)
    print(case)
    a, b = results(case)
    print("clever", a)
    print("revm  ", b)


if __name__ == "__main__":
    main()
