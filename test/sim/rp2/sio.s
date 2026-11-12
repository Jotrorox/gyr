@ The SIO's divider and spinlocks (docs/sim_rp2.md §6). Results go to
@ SRAM: 100 / 7 unsigned (14 rem 2), -100 / 7 signed (-14 rem -2), 5 / 0
@ (0xffffffff rem 5), each read 8 cycles after its operands, with
@ DIV_CSR before (not ready, dirty) and after (ready); spinlock 3 claimed
@ (reads 1 << 3), claimed again (0), SPINLOCK_ST, released, claimed.
	.include "rp2.inc"
reset:
	ldr r7, =SIO
	ldr r4, =0x20000000
	movs r0, #100
	movs r1, #7
	str r0, [r7, #0x60]             @ DIV_UDIVIDEND
	str r1, [r7, #0x64]             @ DIV_UDIVISOR
	ldr r2, [r7, #0x78]             @ DIV_CSR: dirty, not ready
	str r2, [r4, #0]
	bl wait8
	ldr r2, [r7, #0x78]             @ ready
	str r2, [r4, #4]
	ldr r2, [r7, #0x74]             @ REMAINDER
	ldr r3, [r7, #0x70]             @ QUOTIENT
	str r3, [r4, #8]
	str r2, [r4, #12]
	movs r0, #100
	negs r0, r0
	str r0, [r7, #0x68]             @ DIV_SDIVIDEND
	str r1, [r7, #0x6c]             @ DIV_SDIVISOR
	bl wait8
	ldr r2, [r7, #0x74]
	ldr r3, [r7, #0x70]
	str r3, [r4, #16]
	str r2, [r4, #20]
	movs r0, #5
	movs r1, #0
	str r0, [r7, #0x60]
	str r1, [r7, #0x64]
	bl wait8
	ldr r2, [r7, #0x74]
	ldr r3, [r7, #0x70]
	str r3, [r4, #24]
	str r2, [r4, #28]
	ldr r5, =SIO + 0x10c            @ SPINLOCK3
	ldr r0, [r5]                    @ claimed: 8
	ldr r1, [r5]                    @ taken: 0
	ldr r2, [r7, #0x5c]             @ SPINLOCK_ST: 8
	str r0, [r5]                    @ released
	ldr r3, [r5]                    @ claimed again: 8
	str r0, [r4, #32]
	str r1, [r4, #36]
	str r2, [r4, #40]
	str r3, [r4, #44]
	bkpt 0

wait8:	nop                             @ bl 3 + 5 nops + bx 2: past the 8 cycles
	nop
	nop
	nop
	nop
	bx lr
	.include "rp2end.inc"
