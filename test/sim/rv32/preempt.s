# Xh3irq's preemption (docs/sim_rv32.md §6.1), with the dispatch loop of
# the Hazard3 documentation: IRQ 3 at priority 1 is preempted by IRQ 9 at
# priority 3 while its handler waits for it; a second IRQ 3 that arrives
# meanwhile preempts nothing and is not seen by the preempting frame, and
# is dispatched by the first frame's loop before it returns. preempt.sim
# derives the cycles.
# march: rv32imac_zicsr
	.equ	MEIEA, 0xbe0
	.equ	MEIPRA, 0xbe3
	.equ	MEINEXT, 0xbe4
	.equ	MEICONTEXT, 0xbe5
	.globl	_start
_start:
	li	sp, 0x20008000
	la	t0, isr
	csrw	mtvec, t0
	li	t0, 0x02080000		# meiea, window 0: IRQs 3 and 9
	csrw	MEIEA, t0
	li	t0, 0x10000000		# meipra, window 0 (IRQs 0-3): IRQ 3 at 1
	csrw	MEIPRA, t0
	li	t0, 0x00300002		# meipra, window 2 (IRQs 8-11): IRQ 9 at 3
	csrw	MEIPRA, t0
	li	t0, 0x800
	csrw	mie, t0
	li	s0, 0x20000000
	csrsi	mstatus, 8
1:	wfi
	lw	a0, 0(s0)		# until IRQ 3 was handled twice
	addi	a0, a0, -2
	bnez	a0, 1b
	ebreak

# the external interrupt vector: a frame of ra, a0, a1, mepc, meicontext
	.balign	4
isr:
	addi	sp, sp, -32
	sw	ra, 0(sp)
	sw	a0, 4(sp)
	sw	a1, 8(sp)
	csrr	a0, mepc
	sw	a0, 12(sp)
	csrrsi	a0, MEICONTEXT, 2	# and mie.MTIE, mie.MSIE cleared into it
	sw	a0, 16(sp)
	j	next
dispatch:
	csrsi	mstatus, 8		# preemption by a higher priority only
	la	a1, table
	add	a1, a1, a0		# meinext is the IRQ's number times four
	lw	a1, 0(a1)
	jalr	a1
	csrci	mstatus, 8
next:
	csrrsi	a0, MEINEXT, 1		# the next request; meicontext follows it
	bgez	a0, dispatch
	lw	a0, 12(sp)
	csrw	mepc, a0
	lw	a0, 16(sp)
	csrw	MEICONTEXT, a0
	lw	ra, 0(sp)
	lw	a0, 4(sp)
	lw	a1, 8(sp)
	addi	sp, sp, 32
	mret

irq3:
	lw	a0, 0(s0)
	addi	a0, a0, 1
	sw	a0, 0(s0)		# times IRQ 3 was handled
	sw	sp, 16(s0)		# and its frame
2:	lw	a0, 4(s0)		# until IRQ 9 has run
	beqz	a0, 2b
	ret
irq9:
	csrr	a0, MEICONTEXT
	sw	a0, 8(s0)		# meicontext in the preempting handler
	sw	sp, 20(s0)		# and its frame
	li	a0, 1
	sw	a0, 4(s0)
	ret
	.balign	4
table:
	.word	0, 0, 0, irq3, 0, 0, 0, 0, 0, irq9
