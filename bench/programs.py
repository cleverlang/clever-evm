#!/usr/bin/env python3
"""Benchmark programs: a tiny assembler and the hand-written compute kernels.

Each program is (name, code bytes, calldata bytes, storage string). The loops are sized so
one transaction uses a few million gas.
"""

OPS = {
    "STOP": 0x00, "ADD": 0x01, "MUL": 0x02, "SUB": 0x03, "DIV": 0x04, "SDIV": 0x05, "MOD": 0x06,
    "SMOD": 0x07, "ADDMOD": 0x08, "MULMOD": 0x09, "EXP": 0x0A, "SIGNEXTEND": 0x0B, "LT": 0x10,
    "GT": 0x11, "SLT": 0x12, "SGT": 0x13, "EQ": 0x14, "ISZERO": 0x15, "AND": 0x16, "OR": 0x17,
    "XOR": 0x18, "NOT": 0x19, "BYTE": 0x1A, "SHL": 0x1B, "SHR": 0x1C, "SAR": 0x1D,
    "KECCAK256": 0x20, "ADDRESS": 0x30, "CALLDATALOAD": 0x35, "CALLDATASIZE": 0x36, "CALLDATACOPY": 0x37,
    "RETURNDATASIZE": 0x3D, "RETURNDATACOPY": 0x3E, "CHAINID": 0x46, "POP": 0x50, "MLOAD": 0x51, "MSTORE": 0x52,
    "SLOAD": 0x54, "SSTORE": 0x55, "JUMP": 0x56, "JUMPI": 0x57, "JUMPDEST": 0x5B, "GAS": 0x5A,
    "LOG3": 0xA3, "RETURN": 0xF3, "REVERT": 0xFD, "STATICCALL": 0xFA, "CALL": 0xF1,
    "TLOAD": 0x5C, "TSTORE": 0x5D, "MCOPY": 0x5E,
}
OPS.update({f"DUP{n}": 0x7F + n for n in range(1, 17)})
OPS.update({f"SWAP{n}": 0x8F + n for n in range(1, 17)})


def asm(src):
    """Assembles `OP`, `PUSH value` (smallest width; PUSHn value for a fixed width), `@label`
    (a JUMPDEST) and `:label` (PUSH2 of the label's offset)."""
    toks = src.split()
    out, fix, labels = [], [], {}
    i = 0
    while i < len(toks):
        t = toks[i]
        if t.startswith("@"):
            labels[t[1:]] = len(out)
            out.append(0x5B)
        elif t.startswith(":"):
            fix.append((len(out) + 1, t[1:]))
            out += [0x61, 0, 0]
        elif t.startswith("PUSH"):
            v = int(toks[i + 1], 0)
            i += 1
            n = int(t[4:]) if len(t) > 4 else max(1, (v.bit_length() + 7) // 8)
            out += [0x5F + n] + list(v.to_bytes(n, "big"))
        else:
            out.append(OPS[t])
        i += 1
    for p, l in fix:
        out[p], out[p + 1] = labels[l] >> 8, labels[l] & 0xFF
    return bytes(out)


RET_TOP = "PUSH 0 MSTORE PUSH 32 PUSH 0 RETURN"

# fib: [n a b] -> loop n times (a, b) = (b, a + b); returns b
FIB = asm(f"""
  PUSH 100000 PUSH 0 PUSH 1
  @loop
    DUP2 DUP2 ADD SWAP2 POP SWAP1
    DUP3 PUSH 1 SWAP1 SUB SWAP3 POP
    DUP3 :loop JUMPI
  {RET_TOP}
""")

# 256-bit arithmetic mix: x = (x * K + i) mod P, x = x ^ (x >> 7), per iteration
ARITH = asm(f"""
  PUSH 60000 PUSH 0x1234567890abcdef1234567890abcdef1234567890abcdef1234567890abcdef
  @loop
    PUSH 0x9e3779b97f4a7c159e3779b97f4a7c159e3779b97f4a7c159e3779b97f4a7c15 MUL
    DUP2 ADD
    PUSH 0xfffffffffffffffffffffffffffffffffffffffffffffffffffffffefffffc2f SWAP1 MOD
    DUP1 PUSH 7 SHR XOR
    SWAP1 PUSH 1 SWAP1 SUB SWAP1
    DUP2 :loop JUMPI
  {RET_TOP}
""")

# division-heavy: x = (x / (i | 3)) + K
DIVS = asm(f"""
  PUSH 60000 PUSH 0xffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff
  @loop
    DUP2 PUSH 3 OR SWAP1 DIV
    PUSH 0xfedcba9876543210fedcba9876543210fedcba9876543210 ADD
    DUP1 DUP3 ADDMOD
    PUSH 0x1000000000000000000000000000000000000000000000000000000000000000 ADD
    SWAP1 PUSH 1 SWAP1 SUB SWAP1
    DUP2 :loop JUMPI
  {RET_TOP}
""")

# memory: mstore/mload a 1 KiB window and keccak it every iteration
MEMK = asm(f"""
  PUSH 20000 PUSH 0
  @loop
    DUP2 DUP2 PUSH 31 AND PUSH 5 SHL MSTORE
    DUP1 PUSH 0x3e0 AND MLOAD ADD
    PUSH 64 PUSH 0 KECCAK256 ADD
    SWAP1 PUSH 1 SWAP1 SUB SWAP1
    DUP2 :loop JUMPI
  {RET_TOP}
""")

# storage: sstore/sload over 64 slots
STOR = asm(f"""
  PUSH 5000 PUSH 1
  @loop
    DUP2 PUSH 63 AND SLOAD ADD
    DUP1 DUP3 PUSH 63 AND SSTORE
    PUSH 1 TLOAD ADD DUP1 PUSH 1 TSTORE
    SWAP1 PUSH 1 SWAP1 SUB SWAP1
    DUP2 :loop JUMPI
  {RET_TOP}
""")

PROGRAMS = [
    ("fib", FIB, b"", "-"),
    ("arith256", ARITH, b"", "-"),
    ("divmod256", DIVS, b"", "-"),
    ("memory+keccak", MEMK, b"", "-"),
    ("storage", STOR, b"", "-"),
]

if __name__ == "__main__":
    for name, code, data, st in PROGRAMS:
        print(name, code.hex(), data.hex() or "-", st)
