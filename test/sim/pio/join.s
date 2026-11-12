@ The FIFOs from the system's side (docs/sim_pio.md §8), with machine 0
@ disabled throughout: DBG_CFGINFO; FJOIN_TX makes the TX FIFO 8 deep and
@ the RX FIFO none (full and empty at once); a ninth word sets TXOVER and
@ is dropped; FJOIN_RX flushes both; then eight words pushed by forced
@ instructions (set x, k; mov isr, x; push noblock) fill the 8-deep RX FIFO.
@ r8 CFGINFO, r9 FLEVEL and r10 FSTAT after 8 TX words, r11 FDEBUG after
@ the ninth, r12 FLEVEL after the flush, r4 FLEVEL and r5 FSTAT after the
@ pushes, r6 and r7 the first two RX words.
	.include "rp2.inc"
	.include "pio.inc"
reset:
	ldr r1, =RESETS_PIO0
	bl unreset
	ldr r7, =PIO0
	ldr r6, =PIO0 + SM0
	ldr r0, [r7, #CFGINFO]
	mov r8, r0
	ldr r0, =(1 << 30) | (3 << 18)  @ FJOIN_TX, both shifts right
	str r0, [r6, #SHIFTCTRL]
	movs r0, #0
1:	str r0, [r7, #TXF0]
	adds r0, #1
	cmp r0, #8
	bne 1b
	ldr r1, [r7, #FLEVEL]
	mov r9, r1
	ldr r1, [r7, #FSTAT]
	mov r10, r1
	str r0, [r7, #TXF0]             @ the ninth
	ldr r1, [r7, #FDEBUG]
	mov r11, r1
	str r1, [r7, #FDEBUG]           @ write 1 to clear
	ldr r0, =(1 << 31) | (3 << 18)  @ FJOIN_RX: both FIFOs flushed
	str r0, [r6, #SHIFTCTRL]
	ldr r1, [r7, #FLEVEL]
	mov r12, r1
	ldr r0, =0xe020                 @ set x, 0
	ldr r2, =0xa0c1                 @ mov isr, x
	ldr r3, =0x8000                 @ push noblock
2:	str r0, [r6, #INSTR]
	str r2, [r6, #INSTR]
	str r3, [r6, #INSTR]
	adds r0, #1
	ldr r1, =0xe028
	cmp r0, r1
	bne 2b
	ldr r4, [r7, #FLEVEL]
	ldr r5, [r7, #FSTAT]
	ldr r6, [r7, #RXF0]
	ldr r7, [r7, #RXF0]
	bkpt 0
	.include "rp2end.inc"
