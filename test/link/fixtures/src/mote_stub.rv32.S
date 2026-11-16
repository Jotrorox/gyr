# The reference link's stand-in for the Mote image (build.sh): mote_cb, a
# function at the address test_link defines it at. Not linked by mote,
# which gets the address from link_define.

	.section .mote, "ax", @progbits
	.globl	mote_cb
	.type	mote_cb, @function
mote_cb:
	ret
