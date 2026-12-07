#!/usr/bin/env bash
# out/rv32/evm_guest.elf: clever-evm as a clever-zkvm guest (tests/rv32/guest.c). The engine
# is `clever wasm-c` (32-bit C without __int128) with its wasm32-only #error guard removed,
# compiled for RV32IM like clever-zkvm's guests (guest/build.sh: Homebrew LLVM, no compressed
# instructions), with clever-zkvm's start.S, mem.c and zkvm.h (read from
# $ZKVM/guest; nothing there is changed) and tests/rv32/link.ld. Checks that every
# instruction is one the zkVM executes.
set -euo pipefail
cd "$(dirname "$0")/.."
export CLEVER_TV=strict
zkvm=${ZKVM:-$PWD/../clever-zkvm}
[[ -f $zkvm/guest/start.S ]] || { echo "rv32: no clever-zkvm guest sources at $zkvm/guest (skipped)"; exit 0; }
L=${LLVM_BIN:-/opt/homebrew/opt/llvm/bin}
o=out/rv32
mkdir -p $o
tools/clever.sh wasm-c src/api.clvr -o $o/clever_evm32.c > /dev/null
sed 's/^#error "Clever wasm32 C.*$//' $o/clever_evm32.c > $o/evm_rv.c
# clean names for the exports: #define clever_evm_X clv_fN_clever_evm_X
grep -oE 'export_name\("clever_evm_[a-z0-9_]+"\)\)\) [a-z0-9_]+ (clv_f[0-9]+_clever_evm_[a-z0-9_]+)\([^;]*\);' $o/evm_rv.c \
  | sed -E 's/^export_name\("([a-z0-9_]+)"\)\)\) ([a-z0-9_]+) (clv_f[0-9]+_[a-z0-9_]+)(\(.*\));/\2 \3\4;\n#define \1 \3/' > $o/evm32.h
cf=(--target=riscv32-unknown-elf -march=rv32im -mabi=ilp32 -O2 -nostdlib -ffreestanding -fno-builtin -fno-pic
    -ffunction-sections -fdata-sections -Wno-unknown-attributes)
$L/clang "${cf[@]}" -c $o/evm_rv.c -o $o/evm.o
$L/clang "${cf[@]}" -std=gnu11 -I $zkvm/guest -I $o -c tests/rv32/guest.c -o $o/guest.o
$L/clang "${cf[@]}" -c $zkvm/guest/start.S -o $o/start.o
$L/clang "${cf[@]}" -std=gnu11 -I $zkvm/guest -c $zkvm/guest/mem.c -o $o/mem.o
${LD_LLD:-$(command -v ld.lld || echo $L/ld.lld)} -T tests/rv32/link.ld --gc-sections -static -nostdlib $o/start.o $o/guest.o $o/evm.o -o $o/evm_guest.elf
$L/llvm-objdump -d -M no-aliases $o/evm_guest.elf > $o/evm_guest.dis
allowed=" lui auipc jal jalr beq bne blt bge bltu bgeu lb lh lw lbu lhu sb sh sw addi slti sltiu"
allowed+=" xori ori andi slli srli srai add sub sll slt sltu xor srl sra or and mul mulh mulhsu"
allowed+=" mulhu div divu rem remu ecall "
# instruction lines: "   addr: <8 hex digits> \t mnemonic \t operands" (clever-zkvm guest/build.sh)
bad=$(awk -v allowed="$allowed" -F'\t' '
  /^ *[0-9a-f]+:/ {
    split($1, a, ":"); enc = a[2]; gsub(/ /, "", enc); m = $2; gsub(/ /, "", m)
    if (length(enc) != 8 || index(allowed, " " m " ") == 0) print $0
  }' $o/evm_guest.dis)
[[ -z $bad ]] || { echo "instructions the zkVM does not execute:"; echo "$bad" | head -10; exit 1; }
echo "rv32: $(grep -cE '^ *[0-9a-f]+:' $o/evm_guest.dis) instructions, all in the zkVM ISA"
$L/llvm-size $o/evm_guest.elf
