# The memory's costs for an RV32 core (docs/sim_rv32.md §7); xip.sim
# derives the cycles from the listing.
# march: rv32imac_zicsr
	.globl	_start
_start:
	li	a0, 3
	lui	a2, 0x20000
1:	addi	a0, a0, -1
	bnez	a0, 1b
	sw	a0, 0(a2)
	lui	a1, 0xd0000
	sw	a2, 0(a1)
	lw	a3, 0(a1)
	ebreak
