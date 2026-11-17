/* The C program of test/export/c on an RV32 test part (docs/export.md §8),
 * for ld.lld: the code from RISCV.boot, .data's bytes after it in flash,
 * .data and .bss from the SRAM's start, the stack's top at 2 KB (the
 * rv32e part's RISCV.stack; the rv32full part has more). The same
 * addresses serve both test parts. */
ENTRY(reset)
MEMORY {
	flash (rx) : ORIGIN = 0x10000000, LENGTH = 16K
	ram (rwx) : ORIGIN = 0x20000000, LENGTH = 2K
}
SECTIONS {
	.text : { KEEP(*(.text.start)) *(.text*) *(.rodata*) *(.srodata*) . = ALIGN(4); } > flash
	__data_load = LOADADDR(.data);
	.data : { __data_start = .; *(.data*) *(.sdata*) . = ALIGN(4); __data_end = .; } > ram AT > flash
	.bss (NOLOAD) : { __bss_start = .; *(.bss*) *(.sbss*) *(COMMON) . = ALIGN(4); __bss_end = .; } > ram
	__stack_top = 0x20000800;
	/DISCARD/ : { *(.comment) *(.note*) *(.riscv.attributes) }
}
