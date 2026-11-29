# The reference link's stand-in for the Gyr image (build.sh): gyr_cb, a
# function at the address test_link defines it at. Not linked by gyr,
# which gets the address from link_define.

	.section .gyr, "ax", @progbits
	.globl	gyr_cb
	.type	gyr_cb, @function
gyr_cb:
	ret
