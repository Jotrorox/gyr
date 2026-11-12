@ arch: armv8-m.main
@ Every ARMv8-M Main and FPv5-SP instruction form the simulator decodes,
@ for --disasm on m33.machine (docs/sim_cm.md §3.1, §3.3, §9): the
@ disassembly must be line for line what arm-none-eabi-objdump -D -b ihex
@ -m armv8-m.main -M force-thumb prints for disasm_v8m.hex, IT blocks
@ included.
	.syntax unified
	.thumb
	.text
start:
	and r0, r1, #255
	ands r8, r9, #0x00ff00ff
	and.w r0, r1, r2, lsl #3
	ands.w r2, r3, r4, asr #32
	and.w r5, r6, r7, ror #7
	bic r0, r1, #255
	bics r8, r9, #0x00ff00ff
	bic.w r0, r1, r2, lsl #3
	bics.w r2, r3, r4, asr #32
	bic.w r5, r6, r7, ror #7
	orr r0, r1, #255
	orrs r8, r9, #0x00ff00ff
	orr.w r0, r1, r2, lsl #3
	orrs.w r2, r3, r4, asr #32
	orr.w r5, r6, r7, ror #7
	orn r0, r1, #255
	orns r8, r9, #0x00ff00ff
	orn.w r0, r1, r2, lsl #3
	orns.w r2, r3, r4, asr #32
	orn.w r5, r6, r7, ror #7
	eor r0, r1, #255
	eors r8, r9, #0x00ff00ff
	eor.w r0, r1, r2, lsl #3
	eors.w r2, r3, r4, asr #32
	eor.w r5, r6, r7, ror #7
	add r0, r1, #255
	adds r8, r9, #0x00ff00ff
	add.w r0, r1, r2, lsl #3
	adds.w r2, r3, r4, asr #32
	add.w r5, r6, r7, ror #7
	adc r0, r1, #255
	adcs r8, r9, #0x00ff00ff
	adc.w r0, r1, r2, lsl #3
	adcs.w r2, r3, r4, asr #32
	adc.w r5, r6, r7, ror #7
	sbc r0, r1, #255
	sbcs r8, r9, #0x00ff00ff
	sbc.w r0, r1, r2, lsl #3
	sbcs.w r2, r3, r4, asr #32
	sbc.w r5, r6, r7, ror #7
	sub r0, r1, #255
	subs r8, r9, #0x00ff00ff
	sub.w r0, r1, r2, lsl #3
	subs.w r2, r3, r4, asr #32
	sub.w r5, r6, r7, ror #7
	rsb r0, r1, #255
	rsbs r8, r9, #0x00ff00ff
	rsb.w r0, r1, r2, lsl #3
	rsbs.w r2, r3, r4, asr #32
	rsb.w r5, r6, r7, ror #7
	add.w r0, sp, #8
	sub.w sp, sp, #256
	add.w r0, sp, r1
	tst r0, #0xff00ff00
	teq r1, #0x80000000
	cmp.w r2, #0x100
	cmn.w r3, #0x1fe
	tst.w r0, r1, lsl #1
	teq r0, r1
	cmp.w r0, r1, lsr #2
	cmn.w r0, r1, rrx
	mov.w r0, #0x10001
	movs.w r9, #1
	mvn r0, #5
	mvns r10, #0xffffffff
	mov.w r0, r1
	movs.w r0, r1
	mov.w r0, r1, lsr #3
	mov.w r0, r1, asr #32
	mov.w r0, r1, rrx
	mov.w r0, r1, ror #3
	mvn.w r0, r1, lsl #2
	mvns.w r0, r1
	lsl.w r0, r1, r2
	lsls.w r0, r1, r2
	lsr.w r0, r1, r2
	asr.w r0, r1, r2
	ror.w r0, r1, r2
	rors.w r0, r1, r2
	movw r0, #0x1234
	movt r0, #0x5678
	addw r0, r1, #0xfff
	subw r0, sp, #1
	adr.w r0, .+0x100
	adr.w r0, .-0x10
	ldr.w r0, [r1, #0x100]
	ldr.w r0, [r1]
	ldr r0, [r1, #-4]
	ldr r0, [r1, #4]!
	ldr r0, [r1], #4
	ldr r0, [r1], #-4
	ldr.w r0, [r1, r2]
	ldr.w r0, [r1, r2, lsl #2]
	ldr.w r0, [pc, #-8]
	ldr.w r0, [pc, #0x100]
	ldr.w pc, [r0, #4]
	ldrb.w r0, [r1, #1]
	ldrb r0, [r1, #-1]!
	ldrsb.w r0, [r1, #1]
	ldrsb r0, [r1], #2
	ldrh.w r0, [r1, #2]
	ldrsh.w r0, [r1, r2]
	ldrsh r0, [r1, #-2]!
	str.w r0, [r1, #0xffc]
	str.w r4, [sp, #-4]!
	ldr.w r4, [sp], #4
	strb.w r0, [r1, r2, lsl #3]
	strh r0, [r1, #-2]
	strh.w r0, [r1, #2]
	ldrt r0, [r1, #4]
	strbt r0, [r1]
	ldrsht r0, [r1, #2]
	pld [r0, #4]
	pld [r0, r1, lsl #1]
	pld [r0, #-8]
	pli [r0, #-4]
	pli [r0, #0x100]
	ldrd r0, r1, [r2, #8]
	ldrd r0, r1, [r2, #-8]!
	ldrd r0, r1, [r2], #-8
	strd r0, r1, [r2]
	strd r4, r5, [sp, #-16]!
	ldrd r0, r1, [pc, #8]
	push.w {r4, r5, r6, r7, r8, lr}
	pop.w {r4, r5, r6, r7, r8, pc}
	ldmia.w r0!, {r1, r2, r8}
	ldmia.w r0, {r1, r8}
	ldmdb r0!, {r1, r2}
	ldmdb r0, {r1, r8}
	stmia.w r0!, {r1, r8}
	stmia.w r0, {r1, r8}
	stmdb r0!, {r1, r2, r8}
	b.w .+0x1000
	b.w .-0x1000
	beq.w .+0x1000
	bne.w .-0x200
	bhi.w .+0x80000
	ble.w .-0xff000
	bl .+0x100
	cbz r0, .+20
	cbnz r7, .+130
	it eq
	moveq r0, #1
	ite ne
	addne r0, #1
	subeq r0, #1
	itt ne
	andsne.w r0, r1, r2
	lslne r0, r1, #3
	itet gt
	movgt r0, r1
	movle r0, #1
	bgt .+0x20
	itttt cs
	ldrcs r0, [r1]
	strcs r0, [r1, #4]
	cmpcs r0, r1
	addcs.w r0, r1, #256
	ittee lt
	lsllt r0, r1
	movlt r0, r1, lsl #4
	negge r0, r1
	mulge r0, r1, r0
	it hi
	bxhi lr
	tbb [pc, r0]
	tbb [r1, r0]
	tbh [r1, r0, lsl #1]
	tbh [pc, r2, lsl #1]
	mul.w r0, r1, r2
	mla r0, r1, r2, r3
	mls r0, r1, r2, r3
	umull r0, r1, r2, r3
	smull r0, r1, r2, r3
	umlal r0, r1, r2, r3
	smlal r0, r1, r2, r3
	sdiv r0, r1, r2
	udiv r0, r1, r2
	bfi r0, r1, #3, #4
	bfi r0, r1, #0, #32
	bfc r0, #3, #4
	ubfx r0, r1, #3, #4
	ubfx r0, r1, #31, #1
	sbfx r0, r1, #3, #4
	clz r0, r1
	rbit r0, r1
	rev.w r0, r1
	rev16.w r0, r1
	revsh.w r0, r1
	sxtb.w r0, r1, ror #8
	sxth.w r0, r1
	uxtb.w r0, r1, ror #16
	uxth.w r9, r1, ror #24
	ssat r0, #8, r1
	ssat r0, #32, r1, asr #3
	ssat r0, #1, r1, lsl #31
	usat r0, #8, r1, lsl #4
	usat r0, #0, r1
	usat r0, #31, r1, asr #1
	ldrex r0, [r1, #4]
	ldrex r0, [r1]
	strex r2, r0, [r1]
	strex r2, r0, [r1, #1020]
	ldrexb r0, [r1]
	ldrexh r0, [r1]
	strexb r2, r0, [r1]
	strexh r2, r0, [r1]
	clrex
	lda r0, [r1]
	ldab r0, [r1]
	ldah r0, [r1]
	stl r0, [r1]
	stlb r0, [r1]
	stlh r0, [r1]
	ldaex r0, [r1]
	ldaexb r0, [r1]
	ldaexh r0, [r1]
	stlex r2, r0, [r1]
	stlexb r2, r0, [r1]
	stlexh r2, r0, [r1]
	mrs r0, basepri
	mrs r0, basepri_max
	mrs r0, faultmask
	mrs r0, msplim
	mrs r0, psplim
	msr basepri, r0
	msr basepri_max, r0
	msr faultmask, r0
	msr msplim, r0
	msr psplim, r1
	cpsid f
	cpsie if
	nop.w
	yield.w
	wfe.w
	wfi.w
	sev.w
	udf.w #1
	vadd.f32 s0, s1, s2
	vadd.f32 s31, s16, s15
	vsub.f32 s0, s1, s2
	vsub.f32 s31, s16, s15
	vmul.f32 s0, s1, s2
	vmul.f32 s31, s16, s15
	vnmul.f32 s0, s1, s2
	vnmul.f32 s31, s16, s15
	vdiv.f32 s0, s1, s2
	vdiv.f32 s31, s16, s15
	vmla.f32 s0, s1, s2
	vmla.f32 s31, s16, s15
	vmls.f32 s0, s1, s2
	vmls.f32 s31, s16, s15
	vnmla.f32 s0, s1, s2
	vnmla.f32 s31, s16, s15
	vnmls.f32 s0, s1, s2
	vnmls.f32 s31, s16, s15
	vfma.f32 s0, s1, s2
	vfma.f32 s31, s16, s15
	vfms.f32 s0, s1, s2
	vfms.f32 s31, s16, s15
	vfnma.f32 s0, s1, s2
	vfnma.f32 s31, s16, s15
	vfnms.f32 s0, s1, s2
	vfnms.f32 s31, s16, s15
	vmaxnm.f32 s0, s1, s2
	vmaxnm.f32 s31, s16, s15
	vminnm.f32 s0, s1, s2
	vminnm.f32 s31, s16, s15
	vseleq.f32 s0, s1, s2
	vselvs.f32 s3, s4, s5
	vselge.f32 s0, s1, s2
	vselgt.f32 s30, s31, s29
	vsqrt.f32 s0, s1
	vabs.f32 s0, s1
	vneg.f32 s31, s30
	vmov.f32 s0, s1
	vmov.f32 s0, #1.0
	vmov.f32 s0, #-0.125
	vmov.f32 s5, #31.0
	vmov.f32 s1, #0.5
	vcmp.f32 s0, s1
	vcmpe.f32 s0, s1
	vcmp.f32 s0, #0
	vcmpe.f32 s3, #0
	vmrs APSR_nzcv, fpscr
	vmrs r0, fpscr
	vmsr fpscr, r0
	vmov s0, r1
	vmov s31, r12
	vmov r1, s3
	vmov r0, r1, s4, s5
	vmov s3, s4, r0, r1
	vmov r0, r1, d0
	vmov d1, r0, r1
	vldr s0, [r0, #4]
	vldr s0, [r0]
	vstr s0, [r0, #-4]
	vstr s31, [sp, #1020]
	vldr s1, [pc, #8]
	vldr d0, [r0]
	vstr d7, [r1, #-8]
	vpush {s16-s19}
	vpush {s16}
	vpop {s16-s19}
	vpush {d8-d9}
	vpop {d8}
	vldmia r0!, {s0-s3}
	vldmia r0, {d0-d1}
	vstmia r0, {s0-s1}
	vstmdb r0!, {s0-s3}
	vldmdb r1!, {d2-d4}
	vcvt.s32.f32 s0, s1
	vcvtr.s32.f32 s0, s1
	vcvt.u32.f32 s0, s1
	vcvtr.u32.f32 s2, s3
	vcvt.f32.u32 s0, s1
	vcvt.f32.s32 s0, s31
	vcvta.s32.f32 s0, s1
	vcvtn.s32.f32 s0, s1
	vcvtp.u32.f32 s0, s1
	vcvtm.u32.f32 s0, s1
	vcvt.u16.f32 s0, s0, #8
	vcvt.s16.f32 s3, s3, #1
	vcvt.f32.u16 s0, s0, #16
	vcvt.s32.f32 s0, s0, #1
	vcvt.f32.s32 s0, s0, #16
	vcvt.f32.u32 s4, s4, #32
	vrintz.f32 s0, s1
	vrintr.f32 s0, s1
	vrintx.f32 s0, s1
	vrinta.f32 s0, s1
	vrintn.f32 s0, s1
	vrintp.f32 s0, s1
	vrintm.f32 s0, s1
	it eq
	vaddeq.f32 s0, s1, s2
	itt ne
	vmovne r0, s1
	vldrne s2, [r0]
	ite mi
	vcmpmi.f32 s0, s1
	vcvtpl.s32.f32 s0, s1
	bkpt 0
	.align 2
	.word 0x12345678
