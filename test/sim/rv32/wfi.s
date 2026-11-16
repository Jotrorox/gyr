# WFI and a forced interrupt (docs/sim_rv32.md §6.1, §7): the program
# sleeps until the script pulses IRQ 3, whose handler counts in the SRAM
# and toggles P0; then it sleeps with mstatus.MIE clear, where a request
# wakes it without being taken. wfi.sim derives the cycles.
# march: rv32imac_zicsr
	.equ	MEIEA, 0xbe0
	.equ	MEINEXT, 0xbe4
	.globl	_start
_start:
	la	t0, trap
	csrw	mtvec, t0
	li	t0, 0x00080000		# meiea, window 0: IRQ 3
	csrw	MEIEA, t0
	li	t0, 0x800
	csrw	mie, t0			# mie.MEIE
	li	s0, 0x20000000		# the count
	li	s1, 0x40000000		# the I/O block
	li	t0, 1
	sw	t0, 4(s1)		# OE: P0 is driven
	csrsi	mstatus, 8		# mstatus.MIE
	wfi				# asleep until IRQ 3
	lw	a1, 0(s0)
	csrci	mstatus, 8
	wfi				# woken by the second IRQ 3, which is not taken
	li	a4, 1
	csrsi	mstatus, 8		# now it is
	lw	a1, 0(s0)
	ebreak
	.balign	4
trap:
	csrrsi	a0, MEINEXT, 1		# the request; its force bit goes
	lw	a2, 0(s0)
	addi	a2, a2, 1
	sw	a2, 0(s0)
	lw	a3, 0(s1)
	xori	a3, a3, 1
	sw	a3, 0(s1)		# OUT: P0 toggles
	mret
