@ HardFaults on bad accesses (docs/sim_cm.md §4, §6): a load from no
@ region, an unaligned store, a store to the flash. The handler counts
@ them, records each stacked return address and returns after the
@ faulting 16-bit instruction.
	.include "vectors.inc"
	.equ faults, 0x20000000
	.equ nmi, unused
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
	ldr r0, =0x30000000
	ldr r1, [r0]            @ in no region
	ldr r0, =0x20000101
	str r1, [r0]            @ unaligned
	movs r0, #1
	ldr r2, =0x10000000
	str r0, [r2]            @ the flash is read-only
	ldr r3, =faults
	ldr r3, [r3]
	bkpt 0
hardfault:
	ldr r0, =faults
	ldr r1, [r0]
	adds r1, #1
	str r1, [r0]            @ faults[0]: the count
	lsls r2, r1, #2
	mov r3, sp
	ldr r3, [r3, #24]       @ the stacked return address
	str r3, [r0, r2]        @ faults[k]
	adds r3, #2
	mov r2, sp
	str r3, [r2, #24]       @ return after the faulting instruction
	bx lr
unused:
	bkpt 1
	.ltorg
