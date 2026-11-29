@ The reference link's stand-in for the Gyr image (build.sh): gyr_cb, a
@ Thumb function at the address test_link defines it at. Not linked by
@ gyr, which gets the address from link_define.

	.syntax unified
	.thumb
	.section .gyr, "ax", %progbits
	.global	gyr_cb
	.thumb_func
	.type	gyr_cb, %function
gyr_cb:
	bx	lr
