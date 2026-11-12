@ WFI stops the executed cycles until a scripted interrupt (docs/sim_cm.md
@ §7, §11), and with PRIMASK set it wakes without taking it: the handler
@ runs only after cpsie. wfi.sim derives the cycles.
	.include "vectors.inc"
	.equ count, 0x20000000
	.equ nmi, unused
	.equ hardfault, unused
	.equ svcall, unused
	.equ pendsv, unused
	.equ systick, unused
	.equ irq0, unused
	.equ irq1, unused
	.equ irq2, unused
	.equ irq4, unused
	.equ irq5, unused
reset:
	ldr r0, =0xe000e100     @ NVIC_ISER: IRQ3
	movs r1, #8
	str r1, [r0]
	wfi                     @ until the first IRQ3
	cpsid i
	wfi                     @ until the second, which stays pending
	ldr r0, =count
	ldr r1, [r0]
	movs r4, r1             @ r4: the count before cpsie
	cpsie i                 @ now it is taken
	ldr r1, [r0]
	bkpt 0
irq3:
	ldr r0, =count
	ldr r1, [r0]
	adds r1, #1
	str r1, [r0]
	bx lr
unused:
	bkpt 1
	.ltorg
