/* The C program of test/export/c for the rp2040 (docs/export.md §8). */
MEMORY {
	FLASH (rx) : ORIGIN = 0x10000000, LENGTH = 2048K
	RAM (rwx) : ORIGIN = 0x20000000, LENGTH = 192K
}
ENTRY(reset)
SECTIONS {
	.text : {
		KEEP(*(.boot2))
		KEEP(*(.vectors))
		*(.text*)
		*(.rodata*)
		. = ALIGN(4);
	} > FLASH
	.data : {
		__data_start = .;
		*(.data*)
		. = ALIGN(4);
		__data_end = .;
	} > RAM AT > FLASH
	__data_load = LOADADDR(.data);
	.bss (NOLOAD) : {
		__bss_start = .;
		*(.bss*)
		*(COMMON)
		. = ALIGN(4);
		__bss_end = .;
	} > RAM
	/DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment) }
	__stack_top = 0x20020000;
}
