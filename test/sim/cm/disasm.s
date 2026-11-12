@ Every ARMv6-M instruction form, for --disasm (docs/sim_cm.md §9): the
@ disassembly must be line for line what arm-none-eabi-objdump -D -b ihex
@ -m armv6s-m -M force-thumb prints for disasm.hex.
	.syntax unified
	.cpu cortex-m0plus
	.thumb
	.text
start:
	movs r0, #5
	movs r1, r2
	lsls r0, r1, #3
	lsrs r0, r1, #32
	asrs r0, r1, #1
	adds r0, r1, r2
	subs r0, r1, r2
	adds r0, r1, #7
	subs r0, r1, #0
	cmp r3, #255
	adds r3, #200
	subs r3, #1
	ands r0, r1
	eors r0, r1
	lsls r0, r1
	lsrs r0, r1
	asrs r0, r1
	adcs r0, r1
	sbcs r0, r1
	rors r0, r1
	tst r0, r1
	rsbs r0, r1, #0
	negs r0, r1
	cmp r0, r1
	cmn r0, r1
	orrs r0, r1
	muls r0, r1, r0
	bics r0, r1
	mvns r0, r1
	add r0, r8
	add sp, r1
	add pc, r1
	add r9, pc
	cmp r8, r1
	mov r8, r0
	mov pc, lr
	mov r0, sp
	bx lr
	blx r3
	ldr r0, [pc, #8]
	ldr r1, lit
	str r0, [r1, r2]
	strh r0, [r1, r2]
	strb r0, [r1, r2]
	ldrsb r0, [r1, r2]
	ldr r0, [r1, r2]
	ldrh r0, [r1, r2]
	ldrb r0, [r1, r2]
	ldrsh r0, [r1, r2]
	str r0, [r1, #124]
	ldr r0, [r1]
	strb r0, [r1, #31]
	ldrb r0, [r1, #1]
	strh r0, [r1, #62]
	ldrh r0, [r1, #2]
	str r0, [sp, #1020]
	ldr r0, [sp, #4]
	adr r0, lit
	add r0, sp, #1020
	add sp, #508
	sub sp, #4
	sxth r0, r1
	sxtb r0, r1
	uxth r0, r1
	uxtb r0, r1
	push {r0, r1, r4, lr}
	push {r7}
	pop {r0, r7, pc}
	pop {r4}
	cpsie i
	cpsid i
	rev r0, r1
	rev16 r0, r1
	revsh r0, r1
	bkpt 0x00ab
	nop
	yield
	wfe
	wfi
	sev
	stmia r0!, {r1, r2}
	ldmia r0!, {r1, r2}
	ldmia r0, {r0, r1}
	beq start
	bne fwd
	bhi fwd
	bal fwd
fwd:
	udf #3
	svc #10
	b start
	bl start
	msr PRIMASK, r0
	msr MSP, r1
	msr PSP, r1
	msr CONTROL, r2
	msr APSR_nzcvq, r3
	mrs r0, xPSR
	mrs r0, IPSR
	mrs r1, PRIMASK
	mrs r2, CONTROL
	mrs r2, MSP
	dsb sy
	dmb sy
	isb sy
	.hword 0xf7f1, 0xa234
	.align 2
lit:	.word 0x12345678
	.hword 0xbf00, 0xbf50, 0xbf60, 0xb662, 0xb664, 0xb672, 0xde00, 0xdeff, 0xdfff, 0xbe00, 0x4778, 0x4600, 0x46c8, 0xc000, 0xc8ff, 0xd0fe, 0xe400, 0xe3ff
	.hword 0xf3bf, 0x8f4e, 0xf3bf, 0x8f5e, 0xf3bf, 0x8f61, 0xf3ef, 0x8001, 0xf3ef, 0x8009, 0xf380, 0x8801, 0xf380, 0x8400, 0xf380, 0x8c00
	.hword 0xf000, 0xf800, 0xf3ff, 0xd7ff, 0xf400, 0xd000, 0xf7ff, 0xfffe, 0xb6ff, 0xe800, 0xe7fe
	.hword 0xb910
