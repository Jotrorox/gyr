@ A fault in the HardFault handler: the core locks up (docs/sim_cm.md §4).
	.include "vectors.inc"
	.equ nmi, unused
	.equ svcall, unused
	.equ pendsv, unused
	.equ systick, unused
	.equ irq0, unused
	.equ irq1, unused
	.equ irq2, unused
	.equ irq3, unused
	.equ irq4, unused
	.equ irq5, unused
reset:
	udf #1
hardfault:
	udf #2
unused:
	bkpt 1
