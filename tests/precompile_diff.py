#!/usr/bin/env python3
"""Compare complete results against revm on the changed precompile paths."""
import argparse
from pathlib import Path
import random
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "bench"))
from evm2run import fixture_lines

FAMILIES = (
    "precompile-ecrecover", "precompile-sha256", "precompile-blake2", "precompile-modexp",
    "precompile-bn254", "precompile-bls12-381", "precompile-kzg-point-evaluation", "precompile-identity",
)
SENDER = "11" * 20
ORDER = 0xFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFEBAAEDCE6AF48A03BBFD25E8CD0364141
PRIME = (1 << 256) - 0x1000003D1
GENERATOR = (
    0x79BE667EF9DCBBAC55A06295CE870B07029BFCDB2DCE28D959F2815B16F81798,
    0x483ADA7726A3C4655DA4FBFC0E1108A8FD17B448A68554199C47D08FFB10D4B8,
)
BETA = 0x7AE96A2B657C07106E64479EAC3434E99CF0497512F58995C1396C28719501EE


def tx_line(address, data):
    return f"{SENDER},{10**24:x},0,-,-|{SENDER},{address:040x},0,1000000,{data.hex() or '-'}"


def recover_input(seed, v, r, s):
    return b"".join(x.to_bytes(32, "big") for x in (seed, v, r, s))


def check_generator_table():
    source = (ROOT / "src/secp256k1.clvr").read_text()

    def read(name):
        array = re.search(rf"const {name}: Array<SecpFe, (\d+)> = \[(.*?)\]", source, re.S)
        limbs = [int(x, 16) for x in re.findall(r"0x[\da-fA-F]+", array[2])]
        if len(limbs) != 5 * int(array[1]):
            raise SystemExit(f"{name}: invalid limb count")
        return [sum(limb << (52 * k) for k, limb in enumerate(limbs[i:i + 5]))
                for i in range(0, len(limbs), 5)]

    def add(a, b):
        x, y = a
        u, v = b
        numerator, denominator = (3 * x * x, 2 * y) if a == b else (v - y, u - x)
        slope = numerator * pow(denominator, -1, PRIME) % PRIME
        r = (slope * slope - x - u) % PRIME
        return r, (slope * (x - r) - y) % PRIME

    cur = GENERATOR
    step = add(cur, cur)
    coords = zip(read("SECP4_G_X"), read("SECP4_G_Y"), read("SECP4_PHIG_X"), strict=True)
    for i, (x, y, phi_x) in enumerate(coords):
        if cur != (x, y) or phi_x != x * BETA % PRIME:
            raise SystemExit(f"secp256k1 table mismatch at odd multiple {2 * i + 1}")
        cur = add(cur, step)
    print("secp256k1 generator and endomorphism tables checked", flush=True)


def generated_cases():
    rng = random.Random(25652)
    for i in range(512):
        v = 27 + i % 2
        r = rng.randrange(1, ORDER)
        s = rng.randrange(1, ORDER)
        yield f"ecrecover/random-{i}", tx_line(1, recover_input(rng.getrandbits(256), v, r, s))
    edges = [0, 1, 2, ORDER // 2, ORDER // 2 + 1, ORDER - 1, ORDER, PRIME, (1 << 256) - 1]
    for r in edges:
        for s in edges:
            for v in (27, 28):
                name = f"ecrecover/edge-{v}-{r:x}-{s:x}"
                yield name, tx_line(1, recover_input(rng.getrandbits(256), v, r, s))
    for n in (0, 1, 55, 56, 57, 63, 64, 65, 119, 120, 127, 128, 129, 1024):
        yield f"sha256/size-{n}", tx_line(2, rng.randbytes(n))
    for rounds in (0, 1, 9, 10, 11, 12, 31, 32, 33, 39, 40, 41, 64, 512, 1024):
        for last in (0, 1):
            data = rounds.to_bytes(4, "big") + rng.randbytes(208) + bytes([last])
            yield f"blake2f/rounds-{rounds}-final-{last}", tx_line(9, data)


def results(command, text):
    return subprocess.run(command, input=text, text=True, check=True, capture_output=True).stdout.splitlines()


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--driver", action="append", help="repeat to check several VM drivers")
    ap.add_argument("--revm", default=ROOT / "ref/revm/target/release/revmref")
    args = ap.parse_args()
    check_generator_table()
    cases = [(name, line) for name, line in fixture_lines() if name.startswith(FAMILIES)]
    cases.extend(generated_cases())
    text = "\n".join(line for _, line in cases) + "\n"
    oracle = results([args.revm, "tx"], text)
    if len(oracle) != len(cases):
        raise SystemExit(f"revm produced {len(oracle)} results for {len(cases)} cases")
    for driver in args.driver or [ROOT / "out/test/txdriver", ROOT / "out/test/txdriver-jit"]:
        actual = results([driver], text)
        if len(actual) != len(cases):
            raise SystemExit(f"{driver} produced {len(actual)} results for {len(cases)} cases")
        for (name, _), a, b in zip(cases, actual, oracle):
            if a != b:
                raise SystemExit(f"{driver} differs from revm on {name}\n{a}\n{b}")
        print(f"{Path(driver).name}: {len(cases)}/{len(cases)} match revm", flush=True)


if __name__ == "__main__":
    main()
