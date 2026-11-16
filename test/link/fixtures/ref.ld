/* The reference linker's script (docs/link.md §9): the layout mote's
 * linker makes (§4), written out for arm-none-eabi-ld and ld.lld, so
 * that both put the same bytes at the same addresses. One input section
 * description per region: the files in link order, each file's sections
 * in the order of its section header table. */
SECTIONS
{
	.mote 0x10000400 : { *(.mote) }
	.flash 0x10002000 : { *(.text .text.* .rodata .rodata.* .srodata .srodata.*) }
	.data 0x20001000 : { *(.data .data.* .sdata .sdata.*) }
	.bss 0x20002000 (NOLOAD) : { *(.bss .bss.* .sbss .sbss.*) *(COMMON) }
	/DISCARD/ : { *(.ARM.exidx* .ARM.extab* .eh_frame* .comment .note* .ARM.attributes .riscv.attributes) }
}
