# A Hazard3 on the RP2 family's peripheral models (docs/sim_rv32.md §2,
# docs/sim_rp2.md §5, §6): the IO bank and the pads out of reset, GPIO25
# an output of the SIO, and GPIO2's rising edges interrupting through the
# IO bank's line, IRQ 13, which Xh3irq takes; the handler flips GPIO25.
# rp2.sim derives the times.
# march: rv32imac_zicsr
	.equ	RESETS_RESET_CLR, 0x4000f000
	.equ	IO_BANK0, 0x40014000
	.equ	SIO, 0xd0000000
	.equ	MEIEA, 0xbe0
	.equ	MEINEXT, 0xbe4
	.option	norvc
	.globl	_start
_start:
	la	t0, trap
	csrw	mtvec, t0
	li	t0, RESETS_RESET_CLR
	li	t1, (1 << 5) | (1 << 8)	# io_bank0, pads_bank0
	sw	t1, 0(t0)		# out of reset
	li	s1, IO_BANK0
	li	t0, 5
	sw	t0, 8 * 2 + 4(s1)	# GPIO2: the SIO (an input)
	sw	t0, 8 * 25 + 4(s1)	# GPIO25: the SIO
	li	s2, SIO
	li	s3, 1 << 25
	sw	s3, 0x24(s2)		# GPIO_OE_SET: GPIO25 is driven (low)
	li	s4, 1 << 11		# GPIO2's edge_high
	sw	s4, 0x100(s1)		# PROC0_INTE0
	li	t0, 0x20000000		# meiea, window 0: IRQ 13
	csrw	MEIEA, t0
	li	t0, 0x800
	csrw	mie, t0
	csrsi	mstatus, 8
1:	wfi
	j	1b
	.balign	4
trap:
	csrrsi	a0, MEINEXT, 1
	sw	s4, 0xf0(s1)		# INTR0: the edge is cleared (write 1)
	sw	s3, 0x1c(s2)		# GPIO_OUT_XOR
	mret
