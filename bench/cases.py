#!/usr/bin/env python3
"""The benchmark cases, each one transaction in the line format of tests/txtest.py
(`ACCOUNTS|sender,to,value,gas,data`), the same for both engines:

  kernels       bench/programs.py's hand-written loops (fib, 256-bit arithmetic, division,
                memory + keccak, storage + transient storage)
  evm-bench/*   the programs of ipsilon/evm-benchmarks (deps/evmbench, pinned): snailtracer,
                swap_math, blake2b_huff/_shifts, sha1_divs/_shifts, structarray_alloc,
                weierstrudel (the last call data of each)
  erc20         an ERC-20 transfer (bench/sol/Amm.sol, solc 0.8.38 --optimize)
  swap          a Uniswap V2-style pair swap: transferFrom into the pair, the
                constant-product price, transfer out (calls into two token contracts)
  precompiles   loops of STATICCALLs to sha256 (32 bytes) and ecrecover, and of KECCAK256
"""
import glob
import json
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "bench"))
from keccak import keccak256  # noqa: E402
from programs import PROGRAMS, asm  # noqa: E402

SENDER = "20" * 20
CONTRACT = "10" * 20
FUND = f"{10 ** 24:x}"


def h(x):
    s = x[2:] if x.startswith("0x") else x
    return s.lstrip("0") or "0"


def hb(x):
    s = x[2:] if x.startswith("0x") else x
    return s or "-"


def slot_map(key_hex40, slot):
    return keccak256(bytes.fromhex(key_hex40.rjust(64, "0")) + slot.to_bytes(32, "big")).hex()


def slot_map2(k1, k2, slot):
    inner = keccak256(bytes.fromhex(k1.rjust(64, "0")) + slot.to_bytes(32, "big"))
    return keccak256(bytes.fromhex(k2.rjust(64, "0")) + inner).hex()


def kernels():
    for name, code, data, st in PROGRAMS:
        st2 = "-" if st == "-" else st.replace(",", ".")
        yield name, f"{SENDER},{FUND},0,-,-;{CONTRACT},0,1,{code.hex()},{st2}|{SENDER},{CONTRACT},0,30000000,{data.hex() or '-'}"


def evm_bench():
    for f in sorted(glob.glob(os.path.join(ROOT, "deps", "evmbench", "*.json"))):
        d = json.load(open(f))
        for name, t in d.items():
            tx = t["transaction"]
            accs = [f"{SENDER},{FUND},0,-,-"]
            for a, acc in t["pre"].items():
                if acc["code"] in ("", "0x"):
                    continue
                stg = ".".join(f"{h(k)}:{h(v)}" for k, v in acc.get("storage", {}).items()) or "-"
                accs.append(f"{h(a).rjust(40, '0')},{h(acc['balance'])},{int(acc['nonce'], 16)},{hb(acc['code'])},{stg}")
            data = hb(tx["data"][-1])
            gas = int(tx["gasLimit"][-1], 16)
            yield f"evm-bench/{name}", ";".join(accs) + f"|{SENDER},{h(tx['to']).rjust(40, '0')},0,{gas},{data}"


TOKEN0 = "a0" * 20
TOKEN1 = "a1" * 20
PAIR = "b0" * 20
ALICE = SENDER


def amm():
    tok = open(os.path.join(ROOT, "bench", "sol", "Token.bin")).read().strip()
    pair = open(os.path.join(ROOT, "bench", "sol", "Pair.bin")).read().strip()
    bal = 10 ** 24
    # erc20: alice -> bob, both with balances (the common warm-ish case: two nonzero slots)
    bob = "cc" * 20
    st = f"{slot_map(ALICE, 0)}:{bal:x}.{slot_map(bob, 0)}:{bal:x}.2:{2 * bal:x}"
    data = "a9059cbb" + bob.rjust(64, "0") + f"{10 ** 18:064x}"
    yield "erc20 transfer", f"{SENDER},{FUND},0,-,-;{TOKEN0},0,1,{tok},{st}|{SENDER},{TOKEN0},0,100000,{data}"
    # swap: alice approved the pair; the pair holds reserves of both tokens
    r0, r1 = 10 ** 24, 2 * 10 ** 24
    st0 = (f"{slot_map(ALICE, 0)}:{bal:x}.{slot_map(PAIR, 0)}:{r0:x}"
           f".{slot_map2(ALICE, PAIR, 1)}:{(1 << 256) - 1:x}.2:{2 * bal:x}")
    st1 = f"{slot_map(PAIR, 0)}:{r1:x}.{slot_map(ALICE, 0)}:1.2:{2 * bal:x}"
    stp = f"0:{TOKEN0}.1:{TOKEN1}.2:{(r1 << 112) | r0:x}"
    data = "6d9a640a" + f"{10 ** 18:064x}" + f"{1:064x}" + ALICE.rjust(64, "0")
    yield "uniswap-style swap", (f"{SENDER},{FUND},0,-,-;{TOKEN0},0,1,{tok},{st0};{TOKEN1},0,1,{tok},{st1};"
                                 f"{PAIR},0,1,{pair},{stp}|{SENDER},{PAIR},0,300000,{data}")


def precompile_loops():
    # sha256 over 32 bytes, 2000 times
    sha = asm("""
      PUSH 2000
      @loop
        PUSH 32 PUSH 0 PUSH 32 PUSH 0 PUSH 2 GAS STATICCALL POP
        PUSH 1 SWAP1 SUB DUP1 :loop JUMPI
      PUSH 32 PUSH 0 RETURN
    """)
    yield "sha256 precompile x2000", f"{SENDER},{FUND},0,-,-;{CONTRACT},0,1,{sha.hex()},-|{SENDER},{CONTRACT},0,30000000,-"
    # ecrecover of a known signature (it recovers 0xa94f5374fce5edbc8e2a8697c15331677e6ebf0b), 200 times
    h_ = 0x18c547e4f7b0f325ad1e56f57e26c745b09a3e503d86e00e5255ff7f715d3d1c
    r_ = 0x73b1693892219d736caba55bdb67216e485557ea6b6af75f37096c9aa6a5a75f
    s_ = 0xeeb940b1d03b21e36b0e47e79769f095fe2ab855bd91e3a38756b7d75a9c4549
    ec = asm(f"""
      PUSH {h_} PUSH 0 MSTORE PUSH 28 PUSH 32 MSTORE PUSH {r_} PUSH 64 MSTORE PUSH {s_} PUSH 96 MSTORE
      PUSH 200
      @loop
        PUSH 32 PUSH 128 PUSH 128 PUSH 0 PUSH 1 GAS STATICCALL POP
        PUSH 1 SWAP1 SUB DUP1 :loop JUMPI
      PUSH 32 PUSH 128 RETURN
    """)
    yield "ecrecover precompile x200", f"{SENDER},{FUND},0,-,-;{CONTRACT},0,1,{ec.hex()},-|{SENDER},{CONTRACT},0,30000000,-"
    kk = asm("""
      PUSH 20000
      @loop
        PUSH 64 PUSH 0 KECCAK256 PUSH 0 MSTORE
        PUSH 1 SWAP1 SUB DUP1 :loop JUMPI
      PUSH 32 PUSH 0 RETURN
    """)
    yield "keccak256 x20000 (64 B)", f"{SENDER},{FUND},0,-,-;{CONTRACT},0,1,{kk.hex()},-|{SENDER},{CONTRACT},0,30000000,-"


def cases():
    yield from kernels()
    yield from evm_bench()
    yield from amm()
    yield from precompile_loops()


if __name__ == "__main__":
    for n, line in cases():
        print(n, "\t", line[:120])
