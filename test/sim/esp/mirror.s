# The ESP32-C3's mirrors (docs/sim_esp.md §2.1): a word stored through the
# SRAM's instruction bus (iram) is read back through its data bus (dram),
# and the program's first instruction through the cache's data window
# (drom), where the image's flash is seen again.
# march: rv32imc_zicsr
	.include "esp32c3.inc"
	.equ	IRAM, 0x40380000
	.equ	DROM, 0x3C000000
	.globl	_start
	.option	norvc
_start:
	li	s0, IRAM
	li	s1, DRAM
	li	t0, 0x12345678
	sw	t0, 0(s0)		# through iram
	lw	t1, 0(s1)		# back through dram
	sw	t1, 4(s1)
	li	s2, DROM + 0x20
	lw	t2, 0(s2)		# _start's lui, through drom
	sw	t2, 8(s1)
	ebreak
