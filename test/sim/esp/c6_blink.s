# Blink on the ESP32-C6's HP core (docs/sim_esp.md §11): GPIO15 through the
# GPIO matrix (function 1 of its IO MUX register), an output toggled four
# times. c6_blink.sim derives the cycles.
# march: rv32imac_zicsr
# ram: 0x40800000
	.equ	GPIO, 0x60091000
	.equ	IO_MUX, 0x60090000
	.equ	GPIO_OUT_W1TS, 0x08
	.equ	GPIO_OUT_W1TC, 0x0C
	.equ	GPIO_ENABLE_W1TS, 0x24
	.globl	_start
	.option	norvc
_start:
	li	s0, GPIO
	li	s2, IO_MUX
	li	t0, 1 << 12		# mcu_sel 1: the GPIO matrix
	sw	t0, 4 + 4 * 15(s2)
	li	t1, 1 << 15
	sw	t1, GPIO_ENABLE_W1TS(s0)
	li	s1, 2
loop:
	sw	t1, GPIO_OUT_W1TS(s0)	# high
	li	t2, 5
1:	addi	t2, t2, -1
	bnez	t2, 1b
	sw	t1, GPIO_OUT_W1TC(s0)	# low
	li	t2, 5
2:	addi	t2, t2, -1
	bnez	t2, 2b
	addi	s1, s1, -1
	bnez	s1, loop
	ebreak
