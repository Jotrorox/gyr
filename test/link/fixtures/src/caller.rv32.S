# The caller of the RV32 crc32 fixture (test/link/run.sh, docs/link.md
# §9): what a backend's code would be. It is at the test machine's boot
# address; the C objects are linked behind it, and mote link writes the
# address of crc32 and of crc32_calls into the two words at 0x10000ff8.
# It calls crc32 over "123456789" twice and stops at the ebreak with the
# CRC in a0 (0xCBF43926, the check value), the second call's in s1 and
# what crc32_calls() gives, 2, in a1.

	.text
	.globl	_start
_start:
	lui	sp, 0x20008		# the top of the test machine's SRAM
	lui	s0, 0x10001
	lw	t0, -8(s0)		# 0x10000ff8: crc32
	la	a0, message
	li	a1, 9
	jalr	ra, 0(t0)
	mv	s1, a0
	lw	t0, -8(s0)
	la	a0, message
	li	a1, 9
	jalr	ra, 0(t0)
	mv	s2, a0
	lw	t0, -4(s0)		# 0x10000ffc: crc32_calls
	jalr	ra, 0(t0)
	mv	a1, a0
	mv	a0, s2
	ebreak
message:
	.ascii	"123456789"
