#!/usr/bin/env python3
"""Exercise experimental fork 2 and benchmark a signed EVM token transfer.

--signer is a shared library built from clever-pq's generated dist/clever_pq.c.
Pass --vectors pointing to the same repository's tests/vectors. The test-only
signer produces deterministic witnesses before timing and is external to the VM.
"""
import argparse
import ctypes
import json
import os
from pathlib import Path
import re
import statistics
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "bench"))
from keccak import keccak256
from programs import asm

CALLER = bytes.fromhex("11" * 20)
TOKEN = bytes.fromhex("22" * 20)
RECIPIENT = bytes.fromhex("33" * 20)
DSA = {44: (0x12, 1312, 2560, 2420, 15000),
       65: (0x13, 1952, 4032, 3309, 22000),
       87: (0x14, 2592, 4896, 4627, 30000)}
KEM = {768: (0x15, 1184, 2400, 1088), 1024: (0x17, 1568, 3168, 1568)}
COPY_CALLDATA = "CALLDATASIZE PUSH 0 PUSH 0 CALLDATACOPY"
SUFFIX = "@reject PUSH 0 PUSH 0 REVERT"


def word(value):
    if isinstance(value, bytes):
        value = int.from_bytes(value, "big")
    return value.to_bytes(32, "big")


def case(code, data, fork="Q!", storage=None):
    accounts = f"{CALLER.hex()},{10**24:x},0,-,-"
    slots = ".".join(f"{k.hex()}:{v:x}" for k, v in (storage or {}).items()) or "-"
    accounts += f";{TOKEN.hex()},0,1,{code.hex()},{slots}"
    return f"{fork}{accounts}|{CALLER.hex()},{TOKEN.hex()},0,1000000,{data.hex() or '-'}"


def account_storage(result):
    post = result.split(" |", 1)[1].split()
    account = next(acc for acc in post if acc.startswith(TOKEN.hex() + ":"))
    slots = account.split(":")[-1]
    return {word(int(k, 16)): int(v, 16) for k, v in (kv.split("=") for kv in slots.split("."))}


def call_probe(address, gas=None):
    gas_arg = "GAS" if gas is None else f"PUSH {gas}"
    return asm(f"""
        {COPY_CALLDATA}
        PUSH 0 PUSH 0 CALLDATASIZE PUSH 0 PUSH {address} {gas_arg} STATICCALL
        PUSH 0 MSTORE
        RETURNDATASIZE PUSH 0 PUSH 32 RETURNDATACOPY
        RETURNDATASIZE PUSH 32 ADD PUSH 0 RETURN
    """)


def process(cmd, input_text=None, env=None):
    return subprocess.run(cmd, input=input_text, check=True, text=True, capture_output=True,
                          env=env)


def vector_rows(path):
    for stanza in path.read_text().split("\n\n"):
        fields = [line.split("=", 1) for line in stanza.splitlines()
                  if line and not line.startswith("#")]
        if fields:
            yield dict(fields)


def test_vectors(drivers, directory):
    checks = []
    for level, (address, pk_len, _, sig_len, cost) in DSA.items():
        probe = call_probe(address)
        for row in vector_rows(directory / f"mldsa{level}_sigver.vec"):
            # The precompile accepts M'. ACVP external-mu vectors instead supply its hash.
            if row["externalMu"] == "1":
                continue
            message = bytes.fromhex(row["message"])
            if row["interface"] == "external":
                context = bytes.fromhex(row["context"])
                message = bytes([0, len(context)]) + context + message
            data = bytes.fromhex(row["pk"]) + message + bytes.fromhex(row["signature"])
            checks.append((f"ML-DSA-{level}/{row['tcId']}", case(probe, data),
                           word(1) + word(int(row["testPassed"]))))
        for name, data in (("short", b""), ("oversize", bytes(pk_len + 16385 + sig_len))):
            checks.append((f"ML-DSA-{level}/{name}", case(probe, data), word(1) + word(0)))
        checks.extend([
            (f"ML-DSA-{level}/exact-gas", case(call_probe(address, cost), b""), word(1) + word(0)),
            (f"ML-DSA-{level}/low-gas", case(call_probe(address, cost - 1), b""), word(0)),
            (f"ML-DSA-{level}/Cancun", case(probe, b"", ""), word(1)),
            (f"ML-DSA-{level}/Prague", case(probe, b"", "P!"), word(1)),
        ])
    for level, (address, pk_len, sk_len, ct_len) in KEM.items():
        encaps = call_probe(address)
        decaps = call_probe(address + 1)
        for row in vector_rows(directory / f"mlkem{level}_encapdecap.vec"):
            name = f"ML-KEM-{level}/{row['tcId']}"
            match row["function"]:
                case "encapsulation":
                    data = bytes.fromhex(row["ek"] + row["m"])
                    expected = word(1) + bytes.fromhex(row["c"] + row["k"])
                    probe = encaps
                case "decapsulation":
                    data = bytes.fromhex(row["dk"] + row["c"])
                    expected = word(1) + bytes.fromhex(row["k"])
                    probe = decaps
                case "encapsulationKeyCheck" if row["testPassed"] == "0":
                    data = bytes.fromhex(row["ek"]) + bytes(32)
                    expected, probe = word(0), encaps
                case "decapsulationKeyCheck" if row["testPassed"] == "0":
                    data = bytes.fromhex(row["dk"]) + bytes(ct_len)
                    expected, probe = word(0), decaps
                case _:
                    continue
            checks.append((name, case(probe, data), expected))
        checks.extend([
            (f"ML-KEM-{level}/bad-encaps-length", case(encaps, bytes(pk_len)), word(0)),
            (f"ML-KEM-{level}/bad-decaps-length", case(decaps, bytes(sk_len)), word(0)),
        ])
    args = "\n".join(line for _, line, _ in checks) + "\n"
    for driver in drivers:
        results = process([driver], args).stdout.splitlines()
        if len(results) != len(checks):
            raise RuntimeError(f"{driver}: got {len(results)} results for {len(checks)} checks")
        for (name, _, expected), result in zip(checks, results):
            status = result.split(" |", 1)[0].split()
            if len(status) < 4 or status[0] != "ok" or status[2] != expected.hex():
                raise RuntimeError(f"{driver}: {name}: expected {expected.hex()[:128]}, got {result[:160]}")
        print(f"{Path(driver).name}: {len(checks)} STATICCALL checks passed", flush=True)


def signed_transfer(level, signer):
    address, pk_len, sk_len, sig_len, _ = DSA[level]
    amount = 3
    initial_balance = 10
    pk = ctypes.create_string_buffer(pk_len)
    sk = ctypes.create_string_buffer(sk_len)
    sig = ctypes.create_string_buffer(sig_len)
    keygen = getattr(signer, f"pq_mldsa{level}_keygen_internal")
    keygen.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_char_p]
    keygen.restype = None
    keygen(pk, sk, keccak256(f"ML-DSA-{level} benchmark key".encode()))
    sender = keccak256(pk.raw)[12:]
    # Bind the witness to chain 1, this token, the two owners, amount and nonce 0.
    action = word(1) + word(TOKEN) + word(sender) + word(RECIPIENT) + word(amount) + word(0)
    message = b"\0\0" + keccak256(action)
    sign = getattr(signer, f"pq_mldsa{level}_sign_internal")
    sign.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_char_p, ctypes.c_uint64, ctypes.c_char_p]
    sign.restype = ctypes.c_bool
    if not sign(sig, sk, message, len(message), bytes(32)):
        raise RuntimeError(f"ML-DSA-{level} test signing failed")
    sender_slot = keccak256(word(sender) + word(0))
    recipient_slot = keccak256(word(RECIPIENT) + word(0))
    prefix_hash = keccak256(pk.raw + message)
    event = keccak256(b"Transfer(address,address,uint256)")
    data = pk.raw + message + sig.raw
    code = asm(f"""
        CHAINID PUSH 1 EQ ISZERO :reject JUMPI
        ADDRESS PUSH 0x{TOKEN.hex()} EQ ISZERO :reject JUMPI
        CALLDATASIZE PUSH {len(data)} EQ ISZERO :reject JUMPI
        {COPY_CALLDATA}
        PUSH {pk_len + len(message)} PUSH 0 KECCAK256 PUSH 0x{prefix_hash.hex()} EQ ISZERO :reject JUMPI
        PUSH 32 PUSH 0 CALLDATASIZE PUSH 0 PUSH {address} GAS STATICCALL
        ISZERO :reject JUMPI
        RETURNDATASIZE PUSH 32 EQ ISZERO :reject JUMPI
        PUSH 0 MLOAD PUSH 1 EQ ISZERO :reject JUMPI
        PUSH 1 SLOAD :reject JUMPI
        PUSH 1 PUSH 1 SSTORE
        PUSH {amount} PUSH 0x{sender_slot.hex()} SLOAD SUB PUSH 0x{sender_slot.hex()} SSTORE
        PUSH {amount} PUSH 0x{recipient_slot.hex()} SLOAD ADD PUSH 0x{recipient_slot.hex()} SSTORE
        PUSH {amount} PUSH 0 MSTORE
        PUSH 0x{RECIPIENT.hex()} PUSH 0x{sender.hex()} PUSH 0x{event.hex()} PUSH 32 PUSH 0 LOG3
        STOP
        {SUFFIX}
    """)
    storage = {sender_slot: initial_balance, recipient_slot: 2}
    good = case(code, data, storage=storage)
    bad_sig = data[:-sig_len] + bytes([sig.raw[0] ^ 1]) + sig.raw[1:]
    bad = case(code, bad_sig, storage=storage)
    two = good + "|" + good.split("|", 1)[1]
    log = ".".join(t.hex() for t in (event, word(sender), word(RECIPIENT))) + "/" + word(amount).hex()
    after = {sender_slot: initial_balance - amount, recipient_slot: 2 + amount, word(1): 1}
    return good, bad, two, log, after, storage


def check_transfer(driver, level, good, bad, replay, log, after, storage):
    env = dict(os.environ, CLEVER_JIT_STATS="1")
    result = process([driver], f"{good}\n{bad}\n{replay}\n", env)
    for line, statuses, slots in zip(result.stdout.splitlines(), (["ok"], ["revert"], ["ok", "revert"]),
                                     (after, storage, after), strict=True):
        heads = line.split(" |", 1)[0].split(" ; ")
        observed = [h.split()[0] for h in heads]
        expected_logs = [log if status == "ok" else "" for status in statuses]
        observed_logs = [" ".join(h.split()[4:]) for h in heads]
        if observed != statuses or observed_logs != expected_logs or account_storage(line) != slots:
            raise RuntimeError(f"ML-DSA-{level} transfer status, logs or state mismatch: {line}")
    if not any(int(size) > 0 for size in re.findall(r" native=(\d+)", result.stderr)):
        raise RuntimeError(f"ML-DSA-{level}: no JIT compilation reported")
    print(f"ML-DSA-{level}: JIT transfer, tampered signature and replay passed", flush=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--vectors", required=True, type=Path)
    ap.add_argument("--signer", type=Path)
    ap.add_argument("--verify-only", action="store_true")
    ap.add_argument("--driver", default=ROOT / "out/test/txdriver")
    ap.add_argument("--jit-driver", default=ROOT / "out/test/txdriver-jit")
    ap.add_argument("--bench", default=ROOT / "out/bench/txbench-jit")
    ap.add_argument("--revm", default=ROOT / "ref/revm/target/release/revmref")
    ap.add_argument("--classical", type=Path, default=ROOT / "out/bench/sota_precompile_ecrecover_precompile_ecrecover.txt")
    ap.add_argument("--rounds", type=int, default=5)
    ap.add_argument("--json", type=Path)
    args = ap.parse_args()
    test_vectors([args.driver, args.jit_driver], args.vectors)
    if args.verify_only:
        return
    if args.signer is None or args.rounds < 1:
        ap.error("timing requires --signer and at least one round")
    signer = ctypes.CDLL(str(args.signer.resolve()))
    work = ROOT / "out/bench"
    jobs = []
    for level in (44, 65):
        transfer = signed_transfer(level, signer)
        check_transfer(args.jit_driver, level, *transfer)
        path = work / f"pq_token_mldsa{level}.txt"
        path.write_text(transfer[0] + "\n")
        jobs.append((f"Clever JIT ML-DSA-{level} transfer", [args.bench, path], 3000))

    tx = args.classical.read_text()
    if process([args.jit_driver], tx).stdout != process([args.revm, "tx"], tx).stdout:
        raise RuntimeError("classical ecrecover outcome differs from revm")
    jobs.extend([
        ("Clever JIT ecrecover transaction", [args.bench, args.classical], 10000),
        ("revm ecrecover transaction", [args.revm, "txbench", args.classical], 10000),
    ])
    samples = [[] for _ in jobs]
    gas = [set() for _ in jobs]
    for round_no in range(args.rounds):
        order = range(len(jobs))
        for i in reversed(order) if round_no % 2 else order:
            _, command, iters = jobs[i]
            ns, gas_used, status = process(command + [str(iters)]).stdout.split()
            if status != "ok":
                raise RuntimeError(f"{command}: {status}")
            samples[i].append(float(ns))
            gas[i].add(int(gas_used))
    rows = []
    for (name, _, iters), runs, costs in zip(jobs, samples, gas):
        if len(costs) != 1:
            raise RuntimeError(f"{name}: gas changed between runs")
        ns = statistics.median(runs)
        row = dict(name=name, us=ns / 1000, tx_per_s=1e9 / ns, gas=costs.pop(), iterations=iters,
                   runs_ns=runs)
        rows.append(row)
        print(f"{name:36} {row['us']:8.2f} us  {row['tx_per_s']:10,.0f} tx/s  {row['gas']:7,d} gas")
    if args.json:
        args.json.write_text(json.dumps(rows, indent=2) + "\n")


if __name__ == "__main__":
    main()
