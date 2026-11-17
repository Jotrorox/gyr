# A SYSTIMER alarm through the interrupt matrix on the ESP32-C3
# (docs/sim_esp.md §7): comparator 0, one shot at count 1600 (100 us of the
# 16 MHz count), is source 37, mapped to CPU interrupt 5 at priority 1;
# the core sleeps until it, and the handler stores the count it reads and
# acknowledges. systimer.sim derives the cycles.
# march: rv32imc_zicsr
	.include "esp32c3.inc"
	.globl	_start
	.option	norvc
_start:
	la	t0, vectors
	csrw	mtvec, t0
	li	s0, SYSTIMER
	li	s1, MATRIX
	li	s2, DRAM
	li	t0, 5
	sw	t0, 4 * 37(s1)		# source 37, SYSTIMER_TARGET0 -> CPU interrupt 5
	li	t0, 1
	sw	t0, MATRIX_CPU_INT_PRI_0 + 4 * 5(s1)
	li	t0, 1 << 5
	sw	t0, MATRIX_CPU_INT_ENABLE(s1)
	sw	zero, SYSTIMER_TARGET0_HI(s0)
	li	t0, 1600
	sw	t0, SYSTIMER_TARGET0_LO(s0)
	sw	zero, SYSTIMER_TARGET0_CONF(s0)	# one shot, on unit 0
	li	t0, 1
	sw	t0, SYSTIMER_COMP0_LOAD(s0)
	sw	t0, SYSTIMER_INT_ENA(s0)
	li	t0, 0x47000000		# the reset value and target0_work_en
	sw	t0, SYSTIMER_CONF(s0)
	csrsi	mstatus, 8
	wfi
	ebreak
	.org	0xE0			# 0x42000100: mtvec's base is 256-byte aligned
vectors:
	j	exc
	j	exc
	j	exc
	j	exc
	j	exc
	j	alarm
exc:
	ebreak
alarm:
	li	t0, 1 << 30
	sw	t0, SYSTIMER_UNIT0_OP(s0)	# a snapshot of the count
	lw	a0, SYSTIMER_UNIT0_VALUE_LO(s0)
	sw	a0, 0(s2)
	li	t0, 1
	sw	t0, SYSTIMER_INT_CLR(s0)
	lw	a1, 4(s2)
	addi	a1, a1, 1
	sw	a1, 4(s2)		# times taken
	mret
