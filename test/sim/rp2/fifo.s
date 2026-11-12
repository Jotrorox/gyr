@ Two cores and the SIO's FIFOs (docs/sim_rp2.md §6): core 0 starts core 1
@ the way the pico-sdk's multicore_launch_core1 does, through the held
@ core's bootrom (the sequence 0, 0, 1, vector table, stack pointer,
@ entry, each word echoed), then sends 1, 2, 3; core 1 answers each with
@ itself + 100. Both store what SIO_CPUID says.
	.include "rp2.inc"
reset:
	ldr r7, =SIO
	ldr r0, [r7]                    @ CPUID: 0
	ldr r4, =0x20000014
	str r0, [r4]
	adr r4, launch
	movs r5, #0                     @ the step
1:	lsls r0, r5, #2
	ldr r0, [r4, r0]                @ cmd
	cmp r0, #0
	bne 3f
2:	ldr r1, [r7, #0x50]             @ a 0: drain the FIFO first, then sev
	lsls r1, #31
	beq 3f
	ldr r1, [r7, #0x58]
	b 2b
3:	sev
	bl push
	bl pop
	adds r5, #1
	cmp r1, r0                      @ the echo
	beq 4f
	movs r5, #0
4:	cmp r5, #6
	bne 1b
	ldr r4, =0x20000000             @ the exchange
	movs r0, #1
5:	bl push
	bl pop
	str r1, [r4]
	adds r4, #4
	adds r0, #1
	cmp r0, #4
	bne 5b
	bkpt 0

push:	ldr r1, [r7, #0x50]             @ FIFO_ST.rdy
	lsls r1, #30
	bpl push
	str r0, [r7, #0x54]             @ FIFO_WR
	sev
	bx lr
pop:	ldr r1, [r7, #0x50]             @ FIFO_ST.vld
	lsls r1, #31
	bne 6f
	wfe
	b pop
6:	ldr r1, [r7, #0x58]             @ FIFO_RD
	bx lr

core1:
	ldr r7, =SIO
	ldr r0, [r7]                    @ CPUID: 1
	ldr r4, =0x20000010
	str r0, [r4]
7:	bl pop
	movs r0, #100
	adds r0, r1
	bl push
	b 7b

	.align 2
launch:	.word 0, 0, 1, vectors, 0x20041000, core1 + 1
	.include "rp2end.inc"
