@ arch: armv8-m.main
@ Lazy FP stacking (docs/sim_cm.md §3.3, §4.1): Thread mode uses the FPU,
@ so CONTROL.FPCA is set and each interrupt reserves the extended frame
@ (EXC_RETURN 0xffffffe9). IRQ0 does not touch the FPU: the frame's FP
@ area stays unwritten. IRQ1 does: its first FP instruction saves S0-S15
@ and FPSCR into the area, and its return restores them, so Thread mode's
@ S0 and S1 survive IRQ1 overwriting them. lazyfp.sim derives it.
	.include "vectors_v8.inc"
	.equ log, 0x20000000
	.equ nmi, unused
	.equ hardfault, unused
	.equ memmanage, unused
	.equ busfault, unused
	.equ usagefault, unused
	.equ svcall, unused
	.equ pendsv, unused
	.equ systick, unused
	.equ irq2, unused
	.equ irq3, unused
	.equ irq4, unused
	.equ irq5, unused
reset:
	ldr r0, =0xe000ed88     @ CPACR: CP10 and CP11 full access
	ldr r1, =0x00f00000
	str r1, [r0]
	ldr r0, =0xe000e100     @ NVIC_ISER: IRQ0, IRQ1
	movs r1, #3
	str r1, [r0]
	vmov.f32 s0, #1.0       @ an FP context: FPCA
	vmov.f32 s1, #2.0
	ldr r0, =0xe000e200     @ NVIC_ISPR: IRQ0
	movs r1, #1
	str r1, [r0]
	ldr r0, =0xe000e200     @ NVIC_ISPR: IRQ1
	movs r1, #2
	str r1, [r0]
	vadd.f32 s2, s0, s1     @ 3.0 when S0 and S1 came back
	bkpt 0
irq0:
	ldr r1, =log
	mov r0, sp
	str r0, [r1]            @ log[0]: the SP, the extended frame's
	str lr, [r1, #4]        @ log[1]: EXC_RETURN
	ldr r0, [sp, #32]
	str r0, [r1, #8]        @ log[2]: the S0 slot, unwritten
	bx lr
irq1:
	vmov.f32 s0, #3.0       @ the lazy save, then S0 changes
	vmov.f32 s1, #3.0
	ldr r1, =log
	ldr r0, [sp, #32]
	str r0, [r1, #12]       @ log[3]: the S0 slot, saved
	bx lr
unused:
	bkpt 1
	.ltorg
