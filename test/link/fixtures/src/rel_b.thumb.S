@ The every-relocation fixture for Thumb, second object: what rel_a names.

	.syntax unified
	.thumb
	.text
	.global	ext_near
	.thumb_func
	.type	ext_near, %function
ext_near:
	movs	r0, #2
	bx	lr

	.global	ext_func
	.thumb_func
	.type	ext_func, %function
ext_func:
	movs	r0, #3
	bx	lr

	.global	weak_both
	.thumb_func
	.type	weak_both, %function
weak_both:
	movs	r0, #4
	bx	lr

	.global	abs_sym
	.equ	abs_sym, 0x40021234

	.data
	.balign	4
	.global	ext_data
ext_data:
	.word	0x22222222
	.word	shared_common

	.comm	shared_common, 16, 8
