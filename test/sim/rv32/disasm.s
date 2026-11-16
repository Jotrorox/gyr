# Every instruction form the RV32 decoder knows (docs/sim_rv32.md §3, §9),
# for disasm.sim: `mote sim --disasm` prints them as llvm-objdump -d -M
# no-aliases does, which assemble.sh checks when it builds disasm.hex.
# march: rv32imac_zicsr_zifencei_zba_zbb_zbs_zbkb
	.option	norvc
	.globl	_start
_start:
	lui	a0, 0xfffff
	lui	t6, 1
	auipc	a1, 0x12345
	jal	ra, _start
	jal	zero, fwd
	jalr	zero, 0(ra)
	jalr	ra, -4(t0)
	jalr	s11, 2047(a5)
	beq	a0, a1, _start
	bne	s0, s1, fwd
	blt	t0, t1, _start
	bge	t2, t3, fwd
	bltu	a6, a7, _start
	bgeu	t4, t5, fwd
	lb	a0, 0(a1)
	lh	a2, -2048(sp)
	lw	a3, 2047(gp)
	lbu	a4, 1(tp)
	lhu	a5, -2(s2)
	sb	a0, 0(a1)
	sh	s3, -2048(s4)
	sw	s5, 2047(s6)
fwd:
	addi	a0, a1, -5
	addi	zero, zero, 0
	slti	s7, s8, 100
	sltiu	s9, s10, -1
	xori	a0, a1, 0x7ff
	ori	a0, a1, -2048
	andi	a0, a1, 15
	slli	a0, a1, 0
	slli	a0, a1, 31
	srli	a0, a1, 1
	srai	a0, a1, 31
	add	a0, a1, a2
	sub	a0, a1, a2
	sll	a0, a1, a2
	slt	a0, a1, a2
	sltu	a0, a1, a2
	xor	a0, a1, a2
	srl	a0, a1, a2
	sra	a0, a1, a2
	or	a0, a1, a2
	and	a0, a1, a2
	fence
	fence	rw, w
	fence.i
	ecall
	ebreak
	mret
	wfi
	csrrw	a0, mstatus, a1
	csrrs	a0, mie, a1
	csrrc	a0, mip, a1
	csrrwi	a0, mtvec, 31
	csrrsi	a0, mscratch, 0
	csrrci	zero, mepc, 8
	csrrw	zero, mcause, a0
	csrrs	a0, mtval, zero
	csrrs	a0, misa, zero
	csrrs	a0, mstatush, zero
	csrrw	zero, mcountinhibit, a0
	csrrs	a0, mcycle, zero
	csrrs	a0, mcycleh, zero
	csrrs	a0, minstret, zero
	csrrs	a0, minstreth, zero
	csrrs	a0, mvendorid, zero
	csrrs	a0, marchid, zero
	csrrs	a0, mimpid, zero
	csrrs	a0, mhartid, zero
	csrrs	a0, 0xbe0, a1
	csrrw	zero, 0xbe3, a1
	csrrsi	a0, 0xbe4, 1
	csrrsi	a0, 0xbe5, 2
	mul	a0, a1, a2
	mulh	a0, a1, a2
	mulhsu	a0, a1, a2
	mulhu	a0, a1, a2
	div	a0, a1, a2
	divu	a0, a1, a2
	rem	a0, a1, a2
	remu	a0, a1, a2
	lr.w	a0, (a1)
	lr.w.aq	a0, (a1)
	lr.w.aqrl a0, (a1)
	sc.w	a0, a2, (a1)
	sc.w.rl	a0, a2, (a1)
	amoswap.w a0, a2, (a1)
	amoadd.w a0, a2, (a1)
	amoxor.w a0, a2, (a1)
	amoand.w a0, a2, (a1)
	amoor.w	a0, a2, (a1)
	amomin.w a0, a2, (a1)
	amomax.w a0, a2, (a1)
	amominu.w a0, a2, (a1)
	amomaxu.w a0, a2, (a1)
	amoadd.w.aq a0, a2, (a1)
	amoadd.w.rl a0, a2, (a1)
	amoswap.w.aqrl t6, s11, (sp)
	sh1add	a0, a1, a2
	sh2add	a0, a1, a2
	sh3add	a0, a1, a2
	andn	a0, a1, a2
	orn	a0, a1, a2
	xnor	a0, a1, a2
	clz	a0, a1
	ctz	a0, a1
	cpop	a0, a1
	max	a0, a1, a2
	maxu	a0, a1, a2
	min	a0, a1, a2
	minu	a0, a1, a2
	sext.b	a0, a1
	sext.h	a0, a1
	zext.h	a0, a1
	rol	a0, a1, a2
	ror	a0, a1, a2
	rori	a0, a1, 31
	orc.b	a0, a1
	rev8	a0, a1
	bclr	a0, a1, a2
	bclri	a0, a1, 31
	bext	a0, a1, a2
	bexti	a0, a1, 0
	binv	a0, a1, a2
	binvi	a0, a1, 5
	bset	a0, a1, a2
	bseti	a0, a1, 17
	pack	a0, a1, a2
	packh	a0, a1, a2
	brev8	a0, a1
	zip	a0, a1
	unzip	a0, a1
	.option	rvc
cfwd:
	c.addi4spn a0, sp, 4
	c.addi4spn s0, sp, 1020
	c.lw	a0, 0(a1)
	c.lw	s1, 124(a5)
	c.sw	a0, 0(a1)
	c.sw	a2, 64(s0)
	c.nop
	c.addi	a0, -32
	c.addi	t6, 31
	c.jal	cfwd
	c.jal	cback
	c.li	a0, 0
	c.li	s11, -1
	c.addi16sp sp, 16
	c.addi16sp sp, -512
	c.lui	a0, 1
	c.lui	t0, 31
	c.lui	s2, 0xfffe0
	c.srli	a0, 1
	c.srli	s0, 31
	c.srai	a1, 1
	c.srai	a5, 31
	c.andi	a0, -1
	c.andi	s1, 31
	c.sub	a0, a1
	c.xor	a2, a3
	c.or	a4, a5
	c.and	s0, s1
	c.j	cfwd
	c.j	cback
	c.beqz	a0, cfwd
	c.bnez	s1, cback
	c.slli	a0, 1
	c.slli	t6, 31
	c.lwsp	a0, 0(sp)
	c.lwsp	ra, 252(sp)
	c.jr	ra
	c.jr	t6
	c.mv	a0, a1
	c.mv	t6, s11
	c.ebreak
	c.jalr	a0
	c.jalr	t0
	c.add	a0, a1
	c.add	s11, t6
	c.swsp	a0, 0(sp)
	c.swsp	t6, 252(sp)
cback:
	c.nop
