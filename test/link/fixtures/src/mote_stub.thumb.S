@ The reference link's stand-in for the Mote image (build.sh): mote_cb, a
@ Thumb function at the address test_link defines it at. Not linked by
@ mote, which gets the address from link_define.

	.syntax unified
	.thumb
	.section .mote, "ax", %progbits
	.global	mote_cb
	.thumb_func
	.type	mote_cb, %function
mote_cb:
	bx	lr
