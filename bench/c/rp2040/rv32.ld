/* The RV32 test parts' bench images (bench/size.sh, docs/rv32.md): flash
 * from RISCV.boot, 0x10000000, the start first; SRAM from 0x20000000. */
MEMORY {
	FLASH (rx) : ORIGIN = 0x10000000, LENGTH = 16K
	RAM (rwx) : ORIGIN = 0x20000000, LENGTH = 2K
}
SECTIONS {
	.text : {
		KEEP(*(.vectors))
		*(.text*)
		*(.rodata*)
		*(.srodata*)
	} > FLASH
	.data : { *(.data*) *(.sdata*) } > RAM AT > FLASH
	.bss : { *(.bss*) *(.sbss*) *(COMMON) } > RAM
}
