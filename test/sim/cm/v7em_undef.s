@ arch: armv8-m.main
@ What ARMv7E-M lacks of ARMv8-M Main, on the Cortex-M4F (docs/targets.md):
@ a load-acquire (LDA), an FPv5 form (VSEL) and an MSR to MSPLIM are each
@ UNDEFINED there, a UsageFault (UNDEFINSTR, CFSR 0x00010000) that the
@ handler logs and skips. Between them the ARMv7E-M instructions the
@ Thumb backend selects run: SDIV, LDREX and STREX, the FPv4 VFMA.
@ Assembled for ARMv8-M Main so that the three can be written at all.
	.include "vectors_v8.inc"
	.equ log, 0x20000000
	.equ word, 0x20000100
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
	ldr r0, =0xe000ed88     @ CPACR: CP10 and CP11, full access
	ldr r1, =0x00f00000
	str r1, [r0]
	dsb
	isb
	ldr r4, =log
	ldr r1, =word
	lda r0, [r1]            @ ARMv8-M: UNDEFINED
	mvn r2, #99             @ -100
	movs r3, #7
	sdiv r5, r2, r3         @ -14
	movs r6, #41
	str r6, [r1]
1:	ldrex r0, [r1]
	adds r0, #1
	strex r2, r0, [r1]
	cmp r2, #0
	bne 1b                  @ the word becomes 42
	vmov.f32 s1, #2.0
	vmov.f32 s2, #3.0
	vmov.f32 s0, #0.5
	vfma.f32 s0, s1, s2     @ 0.5 + 2 * 3 = 6.5
	vseleq.f32 s3, s1, s2  @ FPv5: UNDEFINED
	ldr r0, =0x20007000
	msr msplim, r0          @ ARMv8-M: UNDEFINED
	bkpt #0
usagefault:
	ldr r0, =0xe000ed28     @ CFSR: logged, then cleared
	ldr r1, [r0]
	str r1, [r4], #4
	str r1, [r0]
	ldr r0, [sp, #24]       @ the stacked pc: past the 32-bit instruction
	adds r0, #4
	str r0, [sp, #24]
	bx lr
unused:
	b unused
	.ltorg
