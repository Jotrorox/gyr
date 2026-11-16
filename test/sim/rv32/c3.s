# The ESP32-C3's interrupt matrix (docs/sim_rv32.md §6.2): the test I/O
# block's line, source 5, is mapped to CPU interrupt 7 at priority 2. A
# rising edge on P0 is taken through the vector table's entry 7; with the
# threshold raised to 3 the next one is masked and does not wake the core.
# c3.sim derives the cycles.
# march: rv32imc_zicsr
	.equ	MATRIX, 0x600c2000
	.globl	_start
_start:
	la	t0, vectors
	csrw	mtvec, t0
	li	s0, 0x20000000
	li	s1, 0x40000000		# the I/O block
	li	s2, MATRIX
	li	t0, 7
	sw	t0, 0x14(s2)		# source 5 -> CPU interrupt 7
	li	t0, 2
	sw	t0, 0x130(s2)		# CPU_INT_PRI_7 = 2
	li	t0, 1
	sw	t0, 0x194(s2)		# CPU_INT_THRESH = 1
	li	t0, 0x80
	sw	t0, 0x104(s2)		# CPU_INT_ENABLE: line 7
	li	t0, 1
	sw	t0, 16(s1)		# IRQEN: P0's edge
	csrsi	mstatus, 8
	wfi				# the first edge: taken
	li	t0, 3
	sw	t0, 0x194(s2)		# threshold 3: line 7 is masked
	wfi				# the second edge: nothing wakes the core
	ebreak
	.balign	256
	.option	norvc
vectors:
	j	exc
	j	exc
	j	exc
	j	exc
	j	exc
	j	exc
	j	exc
	j	irq7
	.option	rvc
exc:
	ebreak
irq7:
	lw	a0, 0(s0)
	addi	a0, a0, 1
	sw	a0, 0(s0)		# times taken
	li	a0, 1
	sw	a0, 12(s1)		# EDGE: the request goes
	mret
