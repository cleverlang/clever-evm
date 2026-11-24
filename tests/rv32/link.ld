/* clever-evm as a clever-zkvm guest: the zkVM machine of clever-zkvm/guest/README.md, with
 * room for the engine's 3 MB of code. Text from 0x00010000, then data; the stack grows down
 * from 0x08000000; the engine's buffers (tests/rv32/guest.c) live from 0x10000000, ordinary
 * zero-initialised memory without a segment. */
OUTPUT_ARCH(riscv)
ENTRY(_start)
PHDRS { text PT_LOAD FLAGS(5); data PT_LOAD FLAGS(6); }
SECTIONS
{
  . = 0x00010000;
  .text : { KEEP(*(.text.start)) *(.text .text.*) . = ALIGN(4); } :text
  . = ALIGN(16);
  .rodata : { *(.rodata .rodata.* .srodata .srodata.*) } :data
  .data : { *(.data .data.* .sdata .sdata.*) } :data
  .bss : { __bss_start = .; *(.sbss .sbss.* .bss .bss.* COMMON) . = ALIGN(4); __bss_end = .; } :data
  __image_end = .;
  ASSERT(__image_end <= 0x07000000, "image too large")
  __stack_top = 0x08000000;
}
