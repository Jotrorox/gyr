@ arch: armv8-m.main
@ An atomic increment, LDREX/ADDS/STREX/retry, with an interrupt between
@ the LDREX and the STREX (docs/sim_cm.md §3.1): the entry clears the
@ exclusive monitor, so the STREX fails, and the retry adds to what the
@ handler stored. No increment is lost. strex_irq.sim derives it.
	.include "vectors_v8.inc"
	.equ counter, 0x20000000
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
	ldr r0, =counter
	movs r5, #0             @ the attempts
retry:
	adds r5, #1
	ldrex r1, [r0]
	adds r1, #1
	strex r2, r1, [r0]
	cmp r2, #0
	bne retry
	bkpt 0
irq0:
	ldr r1, =counter        @ the handler's own increment, by 10
	ldr r2, [r1]
	adds r2, #10
	str r2, [r1]
	bx lr
unused:
	bkpt 1
	.ltorg
