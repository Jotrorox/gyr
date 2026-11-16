# The COMDAT fixture, object b (docs/link.md §5): section .text.shared is
# in a COMDAT group with the signature shared_fn in dup_a and in dup_b.
# The first one linked stays, the other is dropped, and both objects'
# references reach the one that stayed.

	.text
	.globl	dup_b
	.type	dup_b, @function
dup_b:
	call	shared_fn
	ret

	.section .text.shared, "axG", @progbits, shared_fn, comdat
	.weak	shared_fn
	.type	shared_fn, @function
shared_fn:
	li	a0, 6
	ret
