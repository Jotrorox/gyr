@ The NMI ignores PRIMASK (docs/sim_cm.md §4, §5): it wakes the core from
@ WFI and is taken at priority -2.
	.include "vectors.inc"
	.equ hardfault, unused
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
	cpsid i
1:	wfi
	b 1b
nmi:
	mrs r0, IPSR            @ 2
	bkpt 0
unused:
	bkpt 1
