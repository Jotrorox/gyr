# The ESP32-C3's mask ROM (docs/sim_esp.md §13): memcpy called through the
# ROM's fixed jump table at 0x40000358 (vendor/esp32c3/rom/
# esp32c3.rom.newlib.ld) copies eight bytes of the program's to SRAM, which
# are read back (memcpy returns its destination in a0); a constant of the
# ROM's is read through the data bus at 0x3FF19C00 (drom1) and through the
# instruction bus at 0x40059C00 (rom1), the same bytes; and the initial
# value of the ROM's data, s_ticks_per_us at 0x3FCDF64C, is read. A trap
# (the fetch from a ROM the simulator has not loaded) stops at the
# handler's ebreak.
# march: rv32imc_zicsr
	.globl	_start
_start:
	la	t0, trap
	csrw	mtvec, t0
	li	sp, 0x3FCDE000
	li	a0, 0x3FC80100
	la	a1, src
	li	a2, 8
	li	t0, 0x40000358
	jalr	ra, 0(t0)
	li	t1, 0x3FC80100
	lw	a3, 0(t1)
	lw	a4, 4(t1)
	li	t1, 0x3FF19C00
	lw	a5, 0(t1)
	li	t1, 0x40059C00
	lw	a6, 0(t1)
	li	t1, 0x3FCDF64C
	lw	a7, 0(t1)
	ebreak
	.org	0xE0		# 0x42000100: the C3's trap base is 256-byte aligned
trap:	ebreak
	.p2align 2
src:	.word	0x11223344, 0x55667788
