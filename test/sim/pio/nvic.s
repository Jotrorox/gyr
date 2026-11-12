@ PIO0's interrupts reaching the NVIC (docs/sim_pio.md §7): machine 0 runs
@ `irq wait 0` then `nop [31]` (wrap 1 -> 0), so flag 0 rises again after
@ each clear; IRQ0_INTE enables it (INTR bit 8) on PIO0_IRQ_0, interrupt 7,
@ whose handler clears it through the IRQ register and counts in r7,
@ stopping the machine at the fifth. IRQ1_INTE enables SM0_RXNEMPTY (INTR
@ bit 0) on PIO0_IRQ_1, interrupt 8: a forced `push noblock` raises it, and
@ its handler reads the word (r6 = word + 1). The core stays on the ring
@ oscillator. r2: INTR at the end, r3: IRQ0_INTS.
@    0: irq wait 0   110 00000 0 0 1 00000 = 0xc020
@    1: nop [31]     101 11111 010 00 010 = 0xbf42
	.include "rp2.inc"
	.include "pio.inc"
reset:
	ldr r1, =RESETS_PIO0
	bl unreset
	ldr r5, =PIO0
	ldr r0, =0xc020
	str r0, [r5, #INSTR_MEM0]
	ldr r0, =0xbf42
	str r0, [r5, #INSTR_MEM0 + 4]
	ldr r4, =PIO0 + SM0
	ldr r0, =1 << 12                @ wrap 1 -> 0
	str r0, [r4, #EXECCTRL]
	ldr r1, =PIO0 + IRQ0_INTE
	ldr r0, =1 << 8
	str r0, [r1]
	movs r0, #1
	str r0, [r1, #IRQ1_INTE - IRQ0_INTE]
	ldr r1, =NVIC_ISER
	ldr r0, =(1 << 7) | (1 << 8)
	str r0, [r1]
	movs r7, #0
	movs r6, #0
	movs r0, #1
	str r0, [r5, #CTRL]
1:	wfi
	cmp r7, #5
	bne 1b
	ldr r0, =0x8000                 @ push noblock, the machine stopped: at once
	str r0, [r4, #INSTR]
2:	cmp r6, #0
	beq 2b
	ldr r1, =PIO0 + INTR
	ldr r2, [r1]
	ldr r3, [r1, #IRQ0_INTS - INTR]
	bkpt 0

irq7:	ldr r0, =PIO0
	movs r1, #1
	str r1, [r0, #IRQ]              @ clear flag 0
	adds r7, #1
	cmp r7, #5
	bne 1f
	movs r1, #0
	str r1, [r0, #CTRL]             @ the fifth: stop the machine
1:	bx lr

irq8:	ldr r0, =PIO0
	ldr r6, [r0, #RXF0]
	adds r6, #1
	bx lr
	.include "rp2end.inc"
