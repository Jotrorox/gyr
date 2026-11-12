@ The vector table of the test programs (docs/sim_cm.md §11): the initial
@ MSP at the top of the test machine's SRAM, then exceptions 1..47; a
@ program defines the handlers it uses and .equ's the rest to `unused`.
	.syntax unified
	.cpu cortex-m0plus
	.thumb
	.text
	.global vectors
vectors:
	.word 0x20008000
	.word reset + 1, nmi + 1, hardfault + 1
	.word 0, 0, 0, 0, 0, 0, 0
	.word svcall + 1, 0, 0, pendsv + 1, systick + 1
	.word irq0 + 1, irq1 + 1, irq2 + 1, irq3 + 1, irq4 + 1, irq5 + 1
	.space 26 * 4
	@ the code starts at 0x100000c0
