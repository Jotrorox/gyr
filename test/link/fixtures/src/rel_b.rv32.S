# The every-relocation fixture for RV32, second object: what rel_a names.

	.text
	.globl	ext_near
	.type	ext_near, @function
ext_near:
	li	a0, 2
	ret

	.globl	ext_func
	.type	ext_func, @function
ext_func:
	li	a0, 3
	ret

	.globl	weak_both
	.type	weak_both, @function
weak_both:
	li	a0, 4
	ret

	.globl	abs_sym
	.equ	abs_sym, 0x40021234

	.data
	.p2align 2
	.globl	ext_data
ext_data:
	.word	0x22222222
	.word	shared_common
	.word	0
	.word	0

	.comm	shared_common, 16, 8
