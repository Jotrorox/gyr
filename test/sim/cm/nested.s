@ Nested interrupts and a tail-chain (docs/sim_cm.md §4, §11): IRQ0 at
@ the lowest priority (0xc0) is preempted by IRQ1 at 0x40, which pends
@ IRQ2 (0x80) and returns: IRQ2 preempts IRQ0's priority, so it is
@ tail-chained, and its return unstacks IRQ1's frame back into IRQ0.
@ Each handler records the MSP; nested.sim derives the cycles.
	.include "vectors.inc"
	.equ flag, 0x20000000
	.equ done, 0x20000004
	.equ snap, 0x20000008
	.equ nmi, unused
	.equ hardfault, unused
	.equ svcall, unused
	.equ pendsv, unused
	.equ systick, unused
	.equ irq3, unused
	.equ irq4, unused
	.equ irq5, unused
reset:
	ldr r0, =0xe000e400     @ NVIC_IPR0: IRQ0 0xc0, IRQ1 0x40, IRQ2 0x80
	ldr r1, =0x008040c0
	str r1, [r0]
	ldr r0, =0xe000e100     @ NVIC_ISER: enable IRQ0..2
	movs r1, #7
	str r1, [r0]
loop:
	wfi
	ldr r0, =done
	ldr r1, [r0]
	cmp r1, #0
	beq loop
	bkpt 0
irq0:
	push {r4, lr}
	ldr r0, =flag
1:	ldr r1, [r0]            @ until IRQ1 has run
	cmp r1, #0
	beq 1b
	ldr r0, =done
	movs r1, #1
	str r1, [r0]
	pop {r4, pc}            @ the return, by POP of an EXC_RETURN
irq1:
	ldr r1, =snap
	mov r0, sp
	str r0, [r1]            @ snap[0]: the MSP in IRQ1
	ldr r0, =0xe000e200     @ NVIC_ISPR: pend IRQ2
	movs r1, #4
	str r1, [r0]
	ldr r0, =flag
	movs r1, #1
	str r1, [r0]
	bx lr
irq2:
	ldr r1, =snap
	mov r0, sp
	str r0, [r1, #4]        @ snap[1]: the MSP in IRQ2
	bx lr
unused:
	bkpt 1
	.ltorg
