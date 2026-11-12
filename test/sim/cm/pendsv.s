@ SVCall and PendSV priorities (docs/sim_cm.md §4, §5): SVCall at 0x40
@ pends PendSV at 0xc0, which cannot preempt it; at the SVC handler's
@ return to Thread mode PendSV is pending above Thread's priority and is
@ tail-chained. Each handler and the main program append to a log.
	.include "vectors.inc"
	.equ nlog, 0x20000000
	.equ log, 0x20000004
	.equ nmi, unused
	.equ hardfault, unused
	.equ systick, unused
	.equ irq0, unused
	.equ irq1, unused
	.equ irq2, unused
	.equ irq3, unused
	.equ irq4, unused
	.equ irq5, unused
reset:
	ldr r0, =0xe000ed20     @ SHPR3: PendSV 0xc0
	ldr r1, =0x00c00000
	str r1, [r0]
	ldr r0, =0xe000ed1c     @ SHPR2: SVCall 0x40
	ldr r1, =0x40000000
	str r1, [r0]
	movs r0, #1
	bl record
	svc 7
	movs r0, #4
	bl record
	bkpt 0
svcall:
	push {lr}
	ldr r0, =0xe000ed04     @ ICSR.PENDSVSET
	ldr r1, =0x10000000
	str r1, [r0]
	movs r0, #2
	bl record
	pop {pc}
pendsv:
	push {lr}
	mrs r0, IPSR            @ 14
	bl record
	pop {pc}
@ record(r0): log[nlog++] = r0
record:
	ldr r1, =nlog
	ldr r2, [r1]
	ldr r3, =log
	strb r0, [r3, r2]
	adds r2, #1
	str r2, [r1]
	bx lr
unused:
	bkpt 1
	.ltorg
