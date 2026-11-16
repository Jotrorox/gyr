@ Core 0 of mixed.sim, the Cortex-M33 (docs/sim_rv32.md §8): it adds 1 to
@ a word ten times with LDREX/STREX while the Hazard3 of mixed.s adds 1 to
@ it ten times with AMOADD.W, counts the STREXs that failed, and waits for
@ the Hazard3's flag. Assembled with mixed.s by assemble.sh.
	.syntax unified
	.thumb
	.word	0x20008000		@ the MSP
	.word	reset + 1
reset:
	ldr	r1, =0x20000100
	movs	r2, #10
1:	ldrex	r0, [r1]
	adds	r0, #1
	strex	r3, r0, [r1]
	cbz	r3, 2f
	adds	r4, #1			@ a STREX that failed
	b	1b
2:	subs	r2, #1
	bne	1b
3:	ldr	r0, [r1, #4]		@ until the Hazard3 is done
	cmp	r0, #0
	beq	3b
	bkpt	0
	.ltorg
