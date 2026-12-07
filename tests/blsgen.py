"""BLS12-381 inputs for the EIP-2537 precompiles in tests/txtest.py's Prague cases: affine
arithmetic over Fp and Fp2 in plain Python (enough for small multiples of the generators),
on-curve points outside the order-r subgroup, and the padded encodings. The generators come
from src/crypto/bls12381.clvr (the vendored library's own constants)."""
import os
import re

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
P = 0x1a0111ea397fe69a4b1ba7b6434bacd764774b84f38512bf6730d2a0f6b0f6241eabfffeb153ffffb9feffffffffaaab
R = 0x73eda753299d7d483339d80809a1d80553bda402fffe5bfeffffffff00000001


def _limbs():
    s = open(os.path.join(ROOT, "src", "crypto", "bls12381.clvr")).read()

    def arr(i):
        return [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]+)", i)]
    g1 = s[s.index("instance Bls12G1"):s.index("instance Bls12G2")]
    g2 = s[s.index("instance Bls12G2"):s.index("// |x| for the BLS parameter")]
    a1 = [x for x in arr(g1)]
    a2 = [x for x in arr(g2)]
    num = lambda ls: sum(v << (64 * i) for i, v in enumerate(ls))
    # G1: [0;6] [4,0..] GX(6) GY(6): the hex literals in order are GX then GY
    g1x, g1y = num(a1[0:6]), num(a1[6:12])
    # G2: b' = [4,0,0,0,0,0,4,...] has no hex literals; GX (12) then GY (12)
    g2x = (num(a2[0:6]), num(a2[6:12]))
    g2y = (num(a2[12:18]), num(a2[18:24]))
    return (g1x, g1y), (g2x, g2y)


G1, G2 = _limbs()


# ---- Fp2 = Fp[u] / (u^2 + 1) ----
def f2add(a, b): return ((a[0] + b[0]) % P, (a[1] + b[1]) % P)
def f2sub(a, b): return ((a[0] - b[0]) % P, (a[1] - b[1]) % P)
def f2mul(a, b): return ((a[0] * b[0] - a[1] * b[1]) % P, (a[0] * b[1] + a[1] * b[0]) % P)
def f2inv(a):
    d = pow(a[0] * a[0] + a[1] * a[1], -1, P)
    return (a[0] * d % P, -a[1] * d % P)


class Curve:
    def __init__(self, add, sub, mul, inv, b, zero, three, two):
        self.add, self.sub, self.mul, self.inv, self.b = add, sub, mul, inv, b
        self.zero, self.three, self.two = zero, three, two

    def padd(self, p, q):
        if p is None:
            return q
        if q is None:
            return p
        (x1, y1), (x2, y2) = p, q
        if x1 == x2:
            if self.add(y1, y2) == self.zero:
                return None
            lam = self.mul(self.mul(self.three, self.mul(x1, x1)), self.inv(self.mul(self.two, y1)))
        else:
            lam = self.mul(self.sub(y2, y1), self.inv(self.sub(x2, x1)))
        x3 = self.sub(self.sub(self.mul(lam, lam), x1), x2)
        return (x3, self.sub(self.mul(lam, self.sub(x1, x3)), y1))

    def pmul(self, k, p):
        acc = None
        while k:
            if k & 1:
                acc = self.padd(acc, p)
            p = self.padd(p, p)
            k >>= 1
        return acc


E1 = Curve(lambda a, b: (a + b) % P, lambda a, b: (a - b) % P, lambda a, b: a * b % P, lambda a: pow(a, -1, P),
           4, 0, 3, 2)
E2 = Curve(f2add, f2sub, f2mul, f2inv, (4, 4), (0, 0), (3, 0), (2, 0))


def fp64(v):
    return v.to_bytes(64, "big")


def enc_g1(pt):
    return bytes(128) if pt is None else fp64(pt[0]) + fp64(pt[1])


def enc_g2(pt):
    return bytes(256) if pt is None else fp64(pt[0][0]) + fp64(pt[0][1]) + fp64(pt[1][0]) + fp64(pt[1][1])


def g1_off_subgroup(r):
    """an on-curve G1 point that is (almost surely) not in the order-r subgroup"""
    while True:
        x = r.randrange(P)
        rhs = (x * x * x + 4) % P
        y = pow(rhs, (P + 1) // 4, P)
        if y * y % P == rhs:
            return (x, y)


def neg1(pt):
    return None if pt is None else (pt[0], (-pt[1]) % P)


def bls_input(r, a):
    """an input for EIP-2537 precompile a (0x0b .. 0x11)"""
    k = r.random()
    if k < 0.15:
        return bytes(r.getrandbits(8) for _ in range(r.choice([0, 64, 128, 160, 256, 288, 384, r.randint(0, 600)])))

    def g1pt():
        c = r.random()
        if c < 0.1:
            return None
        if c < 0.2 and a != 0x0b:
            return g1_off_subgroup(r)
        return E1.pmul(r.randint(1, 30), G1)

    def g2pt():
        return None if r.random() < 0.1 else E2.pmul(r.randint(1, 12), G2)

    if a == 0x0b:
        p1 = g1_off_subgroup(r) if r.random() < 0.2 else g1pt()
        return enc_g1(p1) + enc_g1(g1pt())
    if a == 0x0c:
        return b"".join(enc_g1(g1pt()) + r.getrandbits(256).to_bytes(32, "big") for _ in range(r.randint(1, 3)))
    if a == 0x0d:
        return enc_g2(g2pt()) + enc_g2(g2pt())
    if a == 0x0e:
        return b"".join(enc_g2(g2pt()) + r.getrandbits(256).to_bytes(32, "big") for _ in range(r.randint(1, 2)))
    if a == 0x0f:
        out = b""
        for _ in range(r.randint(1, 2)):
            x, y = r.randint(1, 9), r.randint(1, 6)
            q = E2.pmul(y, G2)
            out += enc_g1(E1.pmul(x, G1)) + enc_g2(q)
            last = neg1(E1.pmul(x * y, G1)) if r.random() < 0.7 else E1.pmul(r.randint(1, 9), G1)
            out += enc_g1(last) + enc_g2(G2)
        return out
    if a == 0x10:
        v = r.randrange(P) if r.random() < 0.9 else P + r.randint(0, 5)
        return fp64(v)
    if a == 0x11:
        return fp64(r.randrange(P)) + fp64(r.randrange(P) if r.random() < 0.9 else P)
    return b""
