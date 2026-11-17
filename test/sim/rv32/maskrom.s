# Calls into the mask ROM of maskrom.machine (tiny_rom.romasm): rom_twice
# (at 0x10, which calls rom_add inside the ROM) of 21, then rom_add (at 0)
# of 2 and 3; reads the ROM's constant through drom and its data's initial
# value in SRAM.
	.globl	_start
_start:
	li	sp, 0x20006000
	li	a0, 21
	li	t0, 0x10
	jalr	ra, 0(t0)
	mv	s0, a0
	li	a0, 2
	li	a1, 3
	jalr	ra, 0(zero)
	mv	s1, a0
	li	t1, 0x30000100
	lw	a2, 0(t1)
	li	t1, 0x20007000
	lw	a3, 0(t1)
	ebreak
