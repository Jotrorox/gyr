# Stores against the write hook's regions (docs/sim_rv32.md §9.3):
# writehook.regions forbids the second store and the amoadd.
# march: rv32imac_zicsr
	.option	norvc
	.globl	_start
_start:
	li	a1, 0x20000100
	li	a0, 5
	sw	a0, 0(a1)		# allowed
	sw	a0, 4(a1)		# 0x10000010: into the freed word
	sb	a0, 3(a1)		# allowed here
	amoadd.w a2, a0, (a1)		# 0x10000018: into the freed word below
	ebreak
