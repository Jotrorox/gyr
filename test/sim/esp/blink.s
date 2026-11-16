# Blink on the ESP32-C3 (docs/sim_esp.md §10): GPIO8, the SuperMini's LED,
# made an output and toggled four times, a counted loop between the
# toggles. blink.sim derives the cycles.
# march: rv32imc_zicsr
	.include "esp32c3.inc"
	.globl	_start
	.option	norvc
_start:
	li	s0, GPIO
	li	t1, 1 << 8
	sw	t1, GPIO_ENABLE_W1TS(s0)	# an output: it drives low
	li	s1, 2			# two periods
loop:
	sw	t1, GPIO_OUT_W1TS(s0)	# high
	li	t2, 10
1:	addi	t2, t2, -1
	bnez	t2, 1b
	sw	t1, GPIO_OUT_W1TC(s0)	# low
	li	t2, 10
2:	addi	t2, t2, -1
	bnez	t2, 2b
	addi	s1, s1, -1
	bnez	s1, loop
	ebreak
