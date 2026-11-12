@ arch: armv8-m.main
@ An IT block across an interrupt (docs/sim_cm.md §3.1, §4.1): IRQ0 comes
@ between the second and third instruction of an ITETE block; the frame's
@ xPSR carries ITSTATE, the handler changes the flags, and the return
@ restores both, so the block ends as it began. it_irq.sim derives it.
	.include "vectors_v8.inc"
	.equ nmi, unused
	.equ hardfault, unused
	.equ memmanage, unused
	.equ busfault, unused
	.equ usagefault, unused
	.equ svcall, unused
	.equ pendsv, unused
	.equ systick, unused
	.equ irq1, unused
	.equ irq2, unused
	.equ irq3, unused
	.equ irq4, unused
	.equ irq5, unused
reset:
	ldr r0, =0xe000e100     @ NVIC_ISER: IRQ0
	movs r1, #1
	str r1, [r0]
	movs r2, #0
	cmp r2, #0              @ Z
	itete eq
	addeq r3, #1            @ runs
	addne r4, #1            @ skipped
	addeq r3, #1            @ runs after the interrupt
	addne r4, #1            @ skipped
	bkpt 0
irq0:
	ldr r5, [sp, #28]       @ the stacked xPSR: Z, T and ITSTATE
	movs r6, #1             @ Z cleared in the handler
	bx lr
unused:
	bkpt 1
	.ltorg
