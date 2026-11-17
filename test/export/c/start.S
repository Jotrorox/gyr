/* The startup of test/export/c/blink.c (docs/export.md §8): the vector
 * table, on the RP2040 Mote's own second stage in front of it (boot2.bin,
 * the first 256 bytes of a Mote image for the part), on the RP2350 the
 * IMAGE_DEF block after it; the reset copies .data from flash, clears
 * .bss and calls main. The linker gives __stack_top, __data_load,
 * __data_start, __data_end, __bss_start and __bss_end. */
	.syntax unified
	.thumb
	.type reset, %function
	.type hang, %function

#ifndef RP2350
	.section .boot2, "a"
	.incbin "boot2.bin"
#endif

	.section .vectors, "a"
	.align 2
	.global vectors
vectors:
	.word __stack_top
	.word reset
	.word hang          /* NMI */
	.word hang          /* HardFault */
#ifdef RP2350
	/* the boot ROM's IMAGE_DEF: an Arm executable, secure, for the RP2350 */
	.word 0xffffded3
	.word 0x10210142
	.word 0x000001ff
	.word 0x00000000
	.word 0xab123579
#endif

	.thumb_func
	.global reset
reset:
	ldr r0, =__data_load
	ldr r1, =__data_start
	ldr r2, =__data_end
1:	cmp r1, r2
	bhs 2f
	ldm r0!, {r3}
	stm r1!, {r3}
	b 1b
2:	ldr r1, =__bss_start
	ldr r2, =__bss_end
	movs r3, #0
3:	cmp r1, r2
	bhs 4f
	stm r1!, {r3}
	b 3b
4:	bl main
	.thumb_func
hang:
	b hang
	.ltorg
