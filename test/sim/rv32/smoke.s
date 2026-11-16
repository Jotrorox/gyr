# The smallest program: a sum, a store to the SRAM, a call and a loop
# (smoke.sim derives the cycles).
	.globl _start
_start:
	li	sp, 0x20008000
	li	a0, 5
	li	a1, 0
1:	add	a1, a1, a0
	addi	a0, a0, -1
	bnez	a0, 1b
	lui	a2, 0x20000
	sw	a1, 0(a2)
	jal	double
	ebreak
double:
	slli	a1, a1, 1
	ret
