# Exceptions (docs/sim_rv32.md §5): a load from no region, a store to the
# flash, a misaligned load and an ecall, each recorded by the handler,
# which steps over the instruction; then an illegal instruction with
# mtvec at an address of no region, which the core cannot leave.
# march: rv32imac_zicsr
	.option	norvc
	.globl	_start
_start:
	la	t0, trap
	csrw	mtvec, t0
	li	s0, 0x20000000
	li	a1, 0x30000000
	lw	a0, 0(a1)		# no region: load access fault (5)
	lui	a1, 0x10000
	sw	a0, 0(a1)		# read-only: store access fault (7)
	lw	a0, 1(s0)		# misaligned: load address misaligned (4)
	ecall				# environment call (11)
	li	t0, 0x30000000
	csrw	mtvec, t0
	.4byte	0			# an illegal instruction, and no handler
	.balign	4
trap:
	csrr	a2, mcause
	sw	a2, 0(s0)
	addi	s0, s0, 4
	csrr	a3, mepc
	addi	a3, a3, 4
	csrw	mepc, a3
	mret
