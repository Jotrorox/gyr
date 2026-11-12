/* The RP2350 bench programs' image (bench/size.sh): flash from 0x10000000
 * (no second stage: the boot ROM finds the IMAGE_DEF block after the
 * vector table), the vector table first; SRAM from 0x20000000, the stack
 * from the top of SRAM9 as Mote's startup has it (CORTEX.stacks[0]). */
MEMORY {
	FLASH (rx) : ORIGIN = 0x10000000, LENGTH = 4096K
	RAM (rwx) : ORIGIN = 0x20000000, LENGTH = 520K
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
