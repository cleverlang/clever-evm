#!/usr/bin/env bash
# Runs out/rv32/evm_guest.elf (tools/build_rv32.sh) in clever-zkvm's RV32IM executor
# ($ZKVM/out/rv32im/rv32im_drv, built by that repository) and checks its committed output:
# transaction result 0, status 0 (STOP), 43112 gas, state root 008e1477...34a41299, the
# values the native build gives (tests/c/smoke.c).
set -euo pipefail
cd "$(dirname "$0")/.."
zkvm=${ZKVM:-$PWD/../clever-zkvm}
drv=$zkvm/out/rv32im/rv32im_drv
[[ -x $drv ]] || { echo "rv32: no clever-zkvm executor at $drv (skipped)"; exit 0; }
out=$("$drv" run -r 0 -p 4096 -m 400000000 out/rv32/evm_guest.elf)
want="output 00000000 00000000 0000a868 00000000 34a41299 70d8d070 4b98dd0c 6cfdacd3 a2e818e3 c0d5498f ed4d1a47 008e1477"
grep -q '^status 0$' <<< "$out" || { echo "$out"; echo "rv32: the guest did not halt cleanly"; exit 1; }
grep -qx "$want" <<< "$out" || { echo "$out"; echo "rv32: wrong output"; exit 1; }
echo "rv32: clever-zkvm ran the transaction in $(grep '^cycles' <<< "$out" | cut -d' ' -f2) cycles: same gas and state root as native"
