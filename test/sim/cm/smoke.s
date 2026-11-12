@ The smallest program: the vector table, a loop of five, and bkpt.
	.syntax unified
	.thumb
	.text
vectors:
	.word 0x20008000        @ the initial MSP: the top of the SRAM
	.word reset + 1
	.word 0, 0
	.space 12 * 4
	.thumb_func
reset:
	movs r0, #5
	movs r1, #0
1:	adds r1, r1, r0
	subs r0, #1
	bne 1b
	bkpt 0
