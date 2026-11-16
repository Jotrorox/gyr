# A core without the A extension (docs/sim_rv32.md §3.2), the ESP32-C3's:
# LR.W is an illegal instruction. Its handler records the cause and steps
# over it; the program then does the addition with interrupts masked, the
# fallback a part without A has.
# march: rv32imc_zicsr
	.globl	_start
_start:
	la	t0, trap
	csrw	mtvec, t0
	li	s0, 0x20000000
	li	a1, 0x20000100
	csrsi	mstatus, 8
	.4byte	0x1005a52f		# lr.w a0, (a1)
	csrrci	t1, mstatus, 8		# interrupts off
	lw	a0, 0(a1)
	addi	a0, a0, 1
	sw	a0, 0(a1)
	csrw	mstatus, t1		# and as they were
	ebreak
	.balign	256			# the C3's mtvec: vectored, 256-byte aligned
trap:
	csrr	a2, mcause
	sw	a2, 0(s0)
	csrr	a3, mepc
	sw	a3, 4(s0)
	addi	a3, a3, 4
	csrw	mepc, a3
	mret
