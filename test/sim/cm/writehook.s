@ The write hook (docs/sim_cm.md §9.3, docs/sim.md §9.3): stores, a push
@ and an exception's stacking checked against writehook.regions.
	.include "vectors.inc"
	.equ nmi, unused
	.equ hardfault, unused
	.equ pendsv, unused
	.equ systick, unused
	.equ irq0, unused
	.equ irq1, unused
	.equ irq2, unused
	.equ irq3, unused
	.equ irq4, unused
	.equ irq5, unused
reset:
	ldr r0, =0x20000100
	movs r1, #5
	str r1, [r0]            @ 0x100000c4: hits 'freed'
	str r1, [r0, #4]        @ outside it
	strb r1, [r0, #3]       @ 0x100000c8: hits it
	push {r1}               @ 0x100000ca: hits 'stack top'
	svc 0                   @ 0x100000cc: its frame hits 'stack top' at the return address
	bkpt 0
svcall:
	bx lr
unused:
	bkpt 1
	.ltorg
