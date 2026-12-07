#!/usr/bin/env python3
"""The 9 fixtures of the benchmark chart (bench/evm2run.py CHART) as transactions, through the
JIT driver and through revm 27.1.0: output, gas, logs and post-state must agree on each.

    python3 -I tests/chart_parity.py [--driver out/test/txdriver-jit]

Needs ref/revm built (tools/build_test.sh) and the JIT drivers (tools/build_jit.sh).
"""
import os
import subprocess
import sys
from pathlib import Path

root = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(root / "bench"))
import evm2run  # noqa: E402

driver = Path(sys.argv[sys.argv.index("--driver") + 1]) if "--driver" in sys.argv else root / "out/test/txdriver-jit"
oracle = root / "ref/revm/target/release/revmref"
env = {**os.environ, "CLEVER_JIT_THRESHOLD": "1"}
passed = set()
for name, line in evm2run.fixture_lines():
    fixture = name.split("/")[0]
    if fixture not in evm2run.CHART:
        continue
    text = line + "\n"
    ours = subprocess.run([driver], input=text, capture_output=True, text=True, check=True, env=env)
    theirs = subprocess.run([oracle, "tx"], input=text, capture_output=True, text=True, check=True, env=env)
    if ours.stdout.strip() != theirs.stdout.strip():
        debug = root / "out/test" / f"chart-parity-{fixture}.txt"
        debug.parent.mkdir(parents=True, exist_ok=True)
        debug.write_text(ours.stdout + "\n" + theirs.stdout)
        raise SystemExit(f"{name}: transaction results differ, see {debug}")
    passed.add(fixture)
    print(f"{fixture}: transaction output, gas, logs and post-state agree", flush=True)
assert passed == set(evm2run.CHART), sorted(set(evm2run.CHART) - passed)
print(f"chart parity: {len(passed)}/{len(evm2run.CHART)} fixtures agree with revm")
