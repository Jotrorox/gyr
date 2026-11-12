@ An interrupt from a pin (docs/sim_cm.md §5, §8.1): a rising edge on P7
@ latches into io.EDGE and holds IRQ5's line high until the handler clears
@ it; the handler toggles P0. pin.sim derives when.
	.include "vectors.inc"
	.equ nmi, unused
	.equ hardfault, unused
	.equ svcall, unused
	.equ pendsv, unused
	.equ systick, unused
	.equ irq0, unused
	.equ irq1, unused
	.equ irq2, unused
	.equ irq3, unused
	.equ irq4, unused
reset:
	ldr r0, =0x40000000
	movs r1, #1
	str r1, [r0, #4]        @ io.OE: P0 an output
	movs r1, #0x80
	str r1, [r0, #16]       @ io.IRQEN: P7's rising edges
	ldr r2, =0xe000e100
	movs r1, #32
	str r1, [r2]            @ NVIC_ISER: IRQ5
loop:
	wfi
	b loop
irq5:
	ldr r0, =0x40000000
	movs r1, #0x80
	str r1, [r0, #12]       @ io.EDGE: clear P7's edge, the line falls
	ldr r1, [r0]
	movs r2, #1
	eors r1, r2
	str r1, [r0]            @ io.OUT: toggle P0
	bx lr
unused:
	bkpt 1
	.ltorg
