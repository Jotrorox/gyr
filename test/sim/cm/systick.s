@ SysTick every 100 cycles toggles P0 through the test I/O block while the
@ core sleeps in WFI (docs/sim_cm.md §7, §8.1); systick.sim derives when.
	.include "vectors.inc"
	.equ nmi, unused
	.equ hardfault, unused
	.equ svcall, unused
	.equ pendsv, unused
	.equ irq0, unused
	.equ irq1, unused
	.equ irq2, unused
	.equ irq3, unused
	.equ irq4, unused
	.equ irq5, unused
reset:
	ldr r0, =0x40000000     @ io.OE: P0 an output (low)
	movs r1, #1
	str r1, [r0, #4]
	ldr r0, =0xe000e010     @ SYST_RVR 99: a period of 100
	ldr r1, =99
	str r1, [r0, #4]
	movs r1, #7             @ SYST_CSR: ENABLE, TICKINT, the processor clock
	str r1, [r0]
loop:
	wfi
	b loop
systick:
	ldr r0, =0x40000000
	ldr r1, [r0]
	movs r2, #1
	eors r1, r2
	str r1, [r0]            @ io.OUT: toggle P0
	bx lr
unused:
	bkpt 1
	.ltorg
