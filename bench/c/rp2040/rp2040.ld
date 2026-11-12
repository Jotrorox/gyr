/* The RP2040 bench programs' image (bench/size.sh): flash from 0x10000100,
 * after the 256 bytes of boot2 (which neither column counts), the vector
 * table first; SRAM from 0x20000000, the stack from the top of SCRATCH_Y
 * as Mote's startup has it (CORTEX.stacks[0]). */
MEMORY {
	FLASH (rx) : ORIGIN = 0x10000100, LENGTH = 2048K - 256
	RAM (rwx) : ORIGIN = 0x20000000, LENGTH = 264K
}
SECTIONS {
	.text : {
		KEEP(*(.vectors))
		*(.text*)
		*(.rodata*)
	} > FLASH
	.data : { *(.data*) } > RAM AT > FLASH
	.bss : { *(.bss*) *(COMMON) } > RAM
}
