# Core 1 of mixed.sim, the Hazard3 (docs/sim_rv32.md §8): it adds 1 to the
# word the Cortex-M33 of mixed.thumb.asm is adding to, ten times with
# AMOADD.W, sets its flag and sleeps. Its store between the M33's LDREX and
# STREX ends the M33's reservation, so no addition is lost.
# march: rv32imac_zicsr
# text: 0x10001000
	.globl	_start
_start:
	li	a1, 0x20000100
	li	a2, 10
	li	a3, 1
1:	amoadd.w a0, a3, (a1)
	addi	a2, a2, -1
	bnez	a2, 1b
	sw	a3, 4(a1)
2:	wfi
	j	2b
