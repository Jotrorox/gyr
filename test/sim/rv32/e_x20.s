# The E subset (docs/sim_rv32.md §3.2): on an RV32E core x15 is a register
# and x20 is not; the instruction that names it is an illegal instruction,
# whose handler records the cause and steps over it.
# march: rv32ec_zicsr
	.globl	_start
_start:
	la	t0, trap
	csrw	mtvec, t0
	li	s0, 0x20000000
	li	a5, 15			# x15, the last register
	.4byte	0x00100a13		# addi s4, zero, 1: x20
	addi	a5, a5, 1
	ebreak
	.balign	4
trap:
	csrr	a0, mcause
	sw	a0, 0(s0)
	csrr	a1, mepc
	sw	a1, 4(s0)
	addi	a1, a1, 4
	csrw	mepc, a1
	mret
