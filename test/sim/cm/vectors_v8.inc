@ The vector table of the ARMv8-M test programs (docs/sim_cm.md §11): as
@ vectors.inc, with MemManage, BusFault and UsageFault at 4, 5 and 6.
	.syntax unified
	.thumb
	.text
	.global vectors
vectors:
	.word 0x20008000
	.word reset + 1, nmi + 1, hardfault + 1
	.word memmanage + 1, busfault + 1, usagefault + 1
	.word 0, 0, 0, 0
	.word svcall + 1, 0, 0, pendsv + 1, systick + 1
	.word irq0 + 1, irq1 + 1, irq2 + 1, irq3 + 1, irq4 + 1, irq5 + 1
	.space 26 * 4
	@ the code starts at 0x100000c0
