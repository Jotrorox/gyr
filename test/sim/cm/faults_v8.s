@ arch: armv8-m.main
@ The UsageFaults of ARMv8-M Main (docs/sim_cm.md §4.1), enabled in SHCSR:
@ an FP instruction with CP10 off (NOCP: the handler enables it and the
@ instruction runs again), a divide by zero with CCR.DIV_0_TRP (DIVBYZERO)
@ and an SP below MSPLIM (STKOF), the last two skipped by the handler.
@ The handler logs each CFSR and clears it (write one to clear).
	.include "vectors_v8.inc"
	.equ log, 0x20000000
	.equ nmi, unused
	.equ hardfault, unused
	.equ memmanage, unused
	.equ busfault, unused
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
	ldr r0, =0xe000ed24     @ SHCSR: USGFAULTENA
	ldr r1, =0x00040000
	str r1, [r0]
	ldr r4, =log
	vmov.f32 s0, #1.0       @ NOCP, then again with CP10 on
	ldr r0, =0xe000ed14     @ CCR: DIV_0_TRP
	ldr r1, [r0]
	orr r1, r1, #0x10
	str r1, [r0]
	movs r1, #5
	movs r2, #0
	movs r3, #7
	udiv r3, r1, r2         @ DIVBYZERO: skipped, r3 stays 7
	ldr r0, =0x20007000
	msr msplim, r0
	sub.w sp, sp, #0x1100   @ STKOF: skipped, SP stays
	bkpt 0
usagefault:
	ldr r0, =0xe000ed28     @ CFSR
	ldr r1, [r0]
	str r1, [r0]            @ cleared
	str r1, [r4], #4
	tst r1, #0x00080000     @ NOCP?
	beq 1f
	ldr r0, =0xe000ed88     @ CPACR: CP10 and CP11 on; the instruction runs again
	ldr r1, =0x00f00000
	str r1, [r0]
	bx lr
1:	ldr r2, [sp, #24]       @ else skip the 32-bit instruction
	adds r2, #4
	str r2, [sp, #24]
	bx lr
unused:
	bkpt 1
	.ltorg
