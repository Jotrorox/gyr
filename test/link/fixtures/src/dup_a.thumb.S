@ The COMDAT fixture, object a (docs/link.md §5): section .text.shared is
@ in a COMDAT group with the signature shared_fn in dup_a and in dup_b.
@ The first one linked stays, the other is dropped, and both objects'
@ references reach the one that stayed.

	.syntax unified
	.thumb
	.text
	.globl	dup_a
	.thumb_func
	.type	dup_a, %function
dup_a:
	push	{r4, lr}
	bl	shared_fn
	pop	{r4, pc}

	.section .text.shared, "axG", %progbits, shared_fn, comdat
	.weak	shared_fn
	.thumb_func
	.type	shared_fn, %function
shared_fn:
	movs	r0, #5
	bx	lr
