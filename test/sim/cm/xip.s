@ Access costs (docs/sim_cm.md §6): the flash's cache misses, the SRAM's
@ wait state, a single-cycle region. xip.sim derives the cycles.
	.syntax unified
	.cpu cortex-m0plus
	.thumb
	.text
	.word 0x20008000, reset + 1
	.space 46 * 4
reset:                          @ 0x100000c0: line 0x100000c0..c7
	movs r0, #3
	ldr r2, =0x20000000
loop:
	subs r0, #1
	bne loop
	str r0, [r2]            @ 0x100000c8: line 0x100000c8..cf
	ldr r1, =0xd0000000
	str r0, [r1]
	ldr r3, [r1]
	bkpt 0
	.ltorg
