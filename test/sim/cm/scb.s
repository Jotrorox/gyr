@ The System Control Block (docs/sim_cm.md §4, §5, §7): SYSRESETREQ (the
@ SRAM keeps a boot count across it), VTOR moved to a copy of the vector
@ table in the SRAM, SysTick on the reference clock with COUNTFLAG and
@ CALIB, WFE woken by SEVONPEND with PRIMASK set, ICSR's pending and
@ active fields, the NVIC's registers read back, and SLEEPONEXIT. The
@ results go to 0x20000000.. for scb.sim to check.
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
	ldr r7, =0x20000000
	ldr r0, [r7]            @ [0]: boots
	adds r0, #1
	str r0, [r7]
	cmp r0, #1
	bne booted
	ldr r0, =0xe000ed0c     @ AIRCR: the key and SYSRESETREQ
	ldr r1, =0x05fa0004
	str r1, [r0]
	bkpt 1                  @ not reached
booted:
	ldr r0, =0x10000000     @ copy the 48 words of the vector table
	ldr r1, =0x20000100
	movs r2, #48
1:	ldm r0!, {r3}
	stm r1!, {r3}
	subs r2, #1
	bne 1b
	ldr r0, =0xe000ed08     @ VTOR: the copy
	ldr r1, =0x20000100
	str r1, [r0]
	ldr r0, =0xe000e400     @ NVIC_IPR0 written and read back
	ldr r1, =0x12345678
	str r1, [r0]
	ldr r1, [r0]
	str r1, [r7, #4]        @ [4]: 0x00004040 (the top two bits of each byte)
	ldr r0, =0xe000e100
	movs r1, #6
	str r1, [r0]            @ NVIC_ISER: IRQ1, IRQ2
	ldr r0, =0xe000e180
	movs r1, #2
	str r1, [r0]            @ NVIC_ICER: IRQ1 off
	ldr r1, [r0]
	str r1, [r7, #8]        @ [8]: 4
	ldr r0, =0xe000e010     @ SysTick: RVR 4 on the reference clock
	movs r1, #4
	str r1, [r0, #4]
	str r1, [r0, #8]        @ CVR: cleared
	ldr r1, [r0, #12]
	str r1, [r7, #12]       @ [12]: CALIB 0 (there is a reference)
	cpsid i
	ldr r2, =0xe000ed10
	movs r1, #0x10
	str r1, [r2]            @ SCR: SEVONPEND
	movs r1, #3
	str r1, [r0]            @ SYST_CSR: ENABLE, TICKINT, the reference clock
	wfe                     @ until SysTick becomes pending
	ldr r1, [r0]
	str r1, [r7, #16]       @ [16]: 0x10003 (COUNTFLAG)
	ldr r1, [r0]
	str r1, [r7, #20]       @ [20]: 3 (the read cleared it)
	ldr r3, =0xe000ed04
	ldr r1, [r3]
	str r1, [r7, #24]       @ [24]: ICSR 0x0400f000 (PENDSTSET, VECTPENDING 15)
	movs r1, #2
	str r1, [r2]            @ SCR: SLEEPONEXIT
	cpsie i                 @ SysTick is taken, and after it the core sleeps
	bkpt 2                  @ not reached: the handler stops the run
systick:
	ldr r3, =0xe000ed04
	ldr r1, [r3]
	str r1, [r7, #28]       @ [28]: ICSR, VECTACTIVE 15
	ldr r1, [r7, #32]
	adds r1, #1
	str r1, [r7, #32]       @ [32]: SysTick entries
	cmp r1, #3
	beq 2f
	bx lr                   @ sleep on exit, until the next
2:	bkpt 0
unused:
	bkpt 3
	.ltorg
