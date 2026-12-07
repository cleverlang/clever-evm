#!/usr/bin/env python3
"""Differential test: clever-evm (tests/c/driver.c) against the revm 27.1.0 oracle (ref/revm).

Generates programs from a seed, runs every case through both, and compares the full result
line (class, gas used, refund, output, changed storage, logs). Programs come from a grammar
biased towards valid execution: pushes of edge-case words, every arithmetic, comparison,
bitwise, memory, storage, transient storage, environment, hashing, log and control opcode
the single-frame engine handles, jumps to real JUMPDESTs, and a RETURN/REVERT/STOP tail;
some programs are raw random bytes. Gas ranges from tight (out-of-gas paths) to ample.

    tests/difftest.py [--n N] [--seed S] [--driver PATH] [--keep FILE]

Exit 1 on any disagreement (the first few are printed; --keep writes all of them).
Cases the engine reports `unsupported` (CALL*, CREATE*, account opcodes) are counted and
skipped. A disagreement may be a third-party bug: triage it before it goes anywhere but
out/ (docs/DESIGN.md §5).
"""
import argparse
import os
import random
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REVM = os.path.join(ROOT, "ref", "revm", "target", "release", "revmref")

M = (1 << 256) - 1
EDGE = [0, 1, 2, 3, 7, 8, 31, 32, 33, 63, 64, 255, 256, 257, 1023, 1024, (1 << 64) - 1, 1 << 64,
        (1 << 64) + 1, (1 << 128) - 1, 1 << 128, (1 << 192) - 1, 1 << 192, (1 << 255) - 1, 1 << 255,
        (1 << 255) + 1, M, M - 1, M - 30, 0xFF << 248]

ARITH = [0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B,
         0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D]
ENV = [0x30, 0x32, 0x33, 0x34, 0x36, 0x38, 0x3A, 0x3D, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46,
       0x47, 0x48, 0x4A, 0x58, 0x59, 0x5A]


def word(r):
    k = r.random()
    if k < 0.45:
        return r.choice(EDGE)
    if k < 0.6:
        return (r.choice(EDGE) + r.randint(-3, 3)) & M
    if k < 0.8:
        return r.getrandbits(r.choice([8, 16, 32, 64, 128, 192, 256]))
    if k < 0.9:
        return r.randint(0, 96)          # memory-sized
    return (M - r.getrandbits(r.choice([8, 64, 200]))) & M


def push(v, r):
    if v == 0 and r.random() < 0.5:
        return [0x5F]
    n = max(1, (v.bit_length() + 7) // 8)
    if r.random() < 0.15:
        n = r.randint(n, 32)
    return [0x5F + n] + list(v.to_bytes(n, "big"))


def small(r):
    return r.choice([0, 1, 2, 31, 32, 33, 64, 100, r.randint(0, 200)])


def gen_program(r):
    if r.random() < 0.05:
        return bytes(r.getrandbits(8) for _ in range(r.randint(1, 80)))
    out = []
    jumps = []        # (position of the PUSH2 immediate) to patch to a JUMPDEST
    dests = []
    depth = 0
    for _ in range(r.randint(1, 60)):
        k = r.random()
        if k < 0.30 or depth < 2:
            out += push(word(r), r)
            depth += 1
        elif k < 0.55:
            op = r.choice(ARITH)
            out.append(op)
            depth -= {0x08: 2, 0x09: 2, 0x15: 0, 0x19: 0}.get(op, 1)
        elif k < 0.62:
            out.append(0x80 + r.randint(0, min(15, max(0, depth - 1))))
            depth += 1
        elif k < 0.68:
            out.append(0x90 + r.randint(0, min(15, max(0, depth - 2))))
        elif k < 0.72:
            out.append(r.choice(ENV))
            depth += 1
        elif k < 0.78:
            # memory: MSTORE / MSTORE8 / MLOAD at a small offset
            op = r.choice([0x52, 0x53, 0x51])
            out += push(small(r), r)
            out.append(op)
            depth += 1 if op == 0x51 else -1
        elif k < 0.83:
            # storage / transient storage at a small key
            op = r.choice([0x54, 0x55, 0x5C, 0x5D])
            out += push(r.randint(0, 5), r)
            out.append(op)
            depth += 0 if op in (0x54, 0x5C) else -1
        elif k < 0.86:
            # copy / hash ops with small ranges
            op = r.choice([0x37, 0x39, 0x5E, 0x20, 0x35, 0x3E])
            if op in (0x37, 0x39, 0x5E):
                out += push(small(r), r) + push(small(r), r) + push(small(r), r)
            elif op == 0x3E:
                out += push(r.choice([0, 0, 1]), r) + push(r.choice([0, 0, 1]), r) + push(0, r)
            elif op == 0x20:
                out += push(small(r), r) + push(small(r), r)
            else:
                out += push(small(r), r)
            out.append(op)
            depth += 1 if op in (0x20, 0x35) else 0
        elif k < 0.89:
            n = r.randint(0, 4)
            for _ in range(n):
                out += push(word(r), r)
            out += push(small(r), r) + push(small(r), r)
            out.append(0xA0 + n)
        elif k < 0.93:
            dests.append(len(out))
            out.append(0x5B)
        elif k < 0.97 and len(jumps) < 4:
            # a forward conditional jump over nothing much, or an unconditional one
            if r.random() < 0.7:
                out += push(r.choice([0, 1, word(r)]), r)
                jumps.append(len(out) + 1)
                out += [0x61, 0, 0, 0x57]
            else:
                jumps.append(len(out) + 1)
                out += [0x61, 0, 0, 0x56]
        else:
            out.append(r.choice([0x50, 0x58, 0x5A, 0x59, 0x49]))
    tail = r.random()
    if tail < 0.4:
        out += push(small(r), r) + push(small(r), r) + [0xF3]
    elif tail < 0.55:
        out += push(small(r), r) + push(small(r), r) + [0xFD]
    elif tail < 0.6:
        out += [0xFE]
    end = len(out)
    out.append(0x5B)
    dests.append(end)
    out += [0x00]
    for p in jumps:
        d = r.choice(dests) if r.random() < 0.9 else r.randint(0, len(out) + 2)
        if p + 1 < len(out):
            out[p] = (d >> 8) & 0xFF
            out[p + 1] = d & 0xFF
    return bytes(out)


def gen_fused(r, base=0, ret=True):
    # the instruction runs the Tier-1 schedule fuses (src/vm/tier1.clvr): comparisons of DUPs and
    # small pushes in front of PUSH JUMPI, DUPn [ISZERO] / OR / AND before PUSH JUMPI, the
    # dispatcher's DUP1 PUSH4 EQ PUSH JUMPI, SWAPn PUSH JUMP, POP POP JUMP, DUPn ADD MLOAD,
    # DUPn PUSH SHL; operands from a small set so the comparisons go both ways. Most jumps go
    # forward; the rest loop until the gas runs out. base: the code offset the program is
    # placed at; ret: it ends in RETURN (else it falls through its last JUMPDEST).
    vals = [0, 1, 2, 3, 31, 32, 0x7FFF, 0xa9059cbb, (1 << 255), M]
    out = []
    jumps = []        # (position of the PUSH2 immediate)
    dests = []
    for _ in range(r.randint(4, 8)):
        out += push(r.choice(vals), r)
    depth = len([b for b in out if 0x5F <= b <= 0x7F])
    cmps = [0x10, 0x11, 0x12, 0x13, 0x14]

    def jmp(op):
        jumps.append(len(out) + 1)
        out.extend([0x61, 0, 0, op])

    for _ in range(r.randint(4, 40)):
        while depth < 6:
            out += push(r.choice(vals), r)
            depth += 1
        k = r.random()
        if k < 0.10:
            dests.append(len(out))
            out.append(0x5B)
        elif k < 0.40:
            # [operands] cmp [ISZERO] PUSH JUMPI
            s = r.randint(0, 5)
            if s == 1:
                out.append(0x80 + r.randint(0, 5))                          # DUPm
                depth += 1
            elif s == 2:
                out += [0x80 + r.randint(0, 5), 0x80 + r.randint(0, 5)]       # DUPn DUPm
                depth += 2
            elif s == 3:
                out += push(r.choice(vals), r) + [0x80 + r.randint(1, 5)]   # PUSH v DUPm
                depth += 2
            elif s == 4:
                out += [0x80 + r.randint(0, 5)] + push(r.choice(vals), r)   # DUPn PUSH v
                depth += 2
            elif s == 5:
                out += [0x80] + push(r.choice([0xa9059cbb, 0x23b872dd, r.getrandbits(32)]), r)
                depth += 2
            out.append(0x14 if s == 5 else r.choice(cmps))
            depth -= 1
            if r.random() < 0.4:
                out.append(0x15)
            jmp(0x57)
            depth -= 2
        elif k < 0.50:
            out.append(0x80 + r.randint(0, 5))
            depth += 1
            if r.random() < 0.5:
                out.append(0x15)
            jmp(0x57)
            depth -= 2
        elif k < 0.58:
            out.append(r.choice([0x16, 0x17]))
            depth -= 1
            jmp(0x57)
            depth -= 2
        elif k < 0.64:
            out.append(0x90 + r.randint(0, 4))
            jmp(0x56)
            depth -= 1
        elif k < 0.70:
            # a dynamic jump: the target under two items (POP POP JUMP), or SWAP1 JUMP / POP JUMP
            jumps.append(len(out) + 1)
            out += [0x61, 0, 0]
            depth += 1
            v = r.random()
            if v < 0.4:
                out += push(r.choice(vals), r) + push(r.choice(vals), r) + [0x50, 0x50, 0x56]
            elif v < 0.7:
                out += push(r.choice(vals), r) + [0x90, 0x56]
                depth += 1
            else:
                out += push(r.choice(vals), r) + [0x50, 0x56]
            depth -= 1
        elif k < 0.78:
            # DUPn ADD MLOAD over small offsets
            out += push(r.choice([0, 1, 32, 64, 100]), r) + push(r.choice([0, 32, 33]), r)
            out += [0x80 + r.randint(1, 3), 0x01, 0x51]
            depth += 2
        elif k < 0.84:
            out += [0x80 + r.randint(0, 5)] + push(r.choice([0, 1, 8, 160, 224, 255]), r) + [0x1B]
            depth += 1
        elif k < 0.90:
            out += push(r.choice([0, 32, 64]), r) + [0x52]                   # MSTORE (S1 at an offset)
            depth -= 1
        elif k < 0.95:
            out += [0x5A]                                                   # GAS: a block boundary
            depth += 1
        else:
            out.append(r.choice([0x01, 0x03, 0x02, 0x16, 0x17, 0x18, 0x19, 0x15, 0x50]))
            depth -= 0 if out[-1] in (0x19, 0x15) else 1
    if ret:
        out += push(32, r) + push(0, r) + [0xF3]
    end = len(out)
    out.append(0x5B)
    dests.append(end)
    out += [0x00]
    for p in jumps:
        fwd = [d for d in dests if d > p]
        d = r.choice(fwd) if fwd and r.random() < 0.85 else r.choice(dests) if r.random() < 0.95 else r.randint(0, len(out))
        d += base
        out[p] = (d >> 8) & 0xFF
        out[p + 1] = d & 0xFF
    return bytes(out)


def gen_arith(r):
    # one operation on 2-3 words, result returned: dense coverage of the 256-bit ops
    op = r.choice(ARITH)
    n = 3 if op in (0x08, 0x09) else 1 if op in (0x15, 0x19) else 2
    out = []
    for _ in range(n):
        out += push(word(r), r)
    out += [op] + push(0, r) + [0x52] + push(32, r) + push(0, r) + [0xF3]
    return bytes(out)


def gen_case(r):
    code = gen_arith(r) if r.random() < 0.3 else gen_program(r)
    data = bytes(r.getrandbits(8) for _ in range(r.choice([0, 0, 4, 32, 36, 68, r.randint(0, 100)])))
    g = r.random()
    gas = r.randint(0, 120) if g < 0.1 else r.randint(100, 30000) if g < 0.3 else r.choice([100000, 1000000, 3000000])
    storage = "-"
    if r.random() < 0.5:
        kv = {r.randint(0, 5): r.choice([1, 2, word(r) or 1]) for _ in range(r.randint(1, 4))}
        storage = ",".join(f"{k:x}:{v:x}" for k, v in sorted(kv.items()))
    return f"{code.hex() or '-'} {data.hex() or '-'} {gas} {storage}"


def run(cmd, text):
    p = subprocess.run(cmd, input=text, capture_output=True, text=True)
    if p.returncode != 0:
        sys.stderr.write(p.stderr)
        raise SystemExit(f"{cmd[0]} exited {p.returncode}")
    return p.stdout.splitlines()


def norm(line):
    # the halt reason (#...) is informational: both engines consume all gas
    return line.split(" #")[0]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--n", type=int, default=20000)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--driver", default=os.path.join(ROOT, "out", "test", "driver"))
    ap.add_argument("--keep")
    a = ap.parse_args()
    r = random.Random(a.seed)
    cases = [gen_case(r) for _ in range(a.n)]
    text = "\n".join(cases) + "\n"
    ours = run([a.driver], text)
    ref = run([REVM, "diff"], text)
    if len(ours) != len(cases) or len(ref) != len(cases):
        raise SystemExit(f"line counts: cases {len(cases)} clever {len(ours)} revm {len(ref)}")
    bad = []
    skipped = 0
    classes = {}
    for c, x, y in zip(cases, ours, ref):
        if x == "unsupported":
            skipped += 1
            continue
        if norm(x) != norm(y):
            bad.append((c, x, y))
        cl = y.split()[0]
        classes[cl] = classes.get(cl, 0) + 1
    print(f"difftest seed {a.seed}: {a.n} cases, {len(bad)} disagreements, {skipped} unsupported, "
          + ", ".join(f"{k} {v}" for k, v in sorted(classes.items())))
    if a.keep and bad:
        with open(a.keep, "w") as f:
            for c, x, y in bad:
                f.write(f"{c}\n  clever {x}\n  revm   {y}\n")
    for c, x, y in bad[:5]:
        print(f"case   {c}\n  clever {x}\n  revm   {y}")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
