# I2C0 on the ESP32-C3 as a master reading an AHT20 (docs/sim_esp.md §6):
# SDA on GPIO5 and SCL on GPIO6 through the GPIO matrix, open drain, at 100
# kHz from the 40 MHz crystal with ESP-IDF's timing for it. The program
# writes the measurement command, then reads seven bytes at a time
# until the status byte is idle. Save the final bytes and the read count.
# march: rv32imc_zicsr
	.include "esp32c3.inc"
	.equ	SIG_SCL, 53
	.equ	SIG_SDA, 54
	.equ	ADDR, 0x38
	.globl	_start
_start:
	li	s0, I2C0
	li	s1, GPIO
	li	s2, IO_MUX
	li	s3, DRAM
	# the pins: function 1 (the matrix), input on, pulled up; open drain
	li	t0, 1 << 12 | 1 << 9 | 1 << 8
	sw	t0, 4 + 4 * 5(s2)
	sw	t0, 4 + 4 * 6(s2)
	li	t0, 1 << 2
	sw	t0, GPIO_PIN0 + 4 * 5(s1)
	sw	t0, GPIO_PIN0 + 4 * 6(s1)
	li	t0, SIG_SDA
	sw	t0, GPIO_FUNC0_OUT_SEL + 4 * 5(s1)
	li	t0, SIG_SCL
	sw	t0, GPIO_FUNC0_OUT_SEL + 4 * 6(s1)
	li	t0, 1 << 6 | 5		# sel: through the matrix, from GPIO5
	sw	t0, GPIO_FUNC0_IN_SEL + 4 * SIG_SDA(s1)
	li	t0, 1 << 6 | 6
	sw	t0, GPIO_FUNC0_IN_SEL + 4 * SIG_SCL(s1)
	# 100 kHz: half a period is 200 cycles of the 40 MHz clock
	sw	zero, I2C_CLK_CONF(s0)		# the crystal, undivided
	li	t0, 199
	sw	t0, I2C_SCL_LOW_PERIOD(s0)
	sw	t0, I2C_SCL_START_HOLD(s0)
	sw	t0, I2C_SCL_RSTART_SETUP(s0)
	sw	t0, I2C_SCL_STOP_HOLD(s0)
	sw	t0, I2C_SCL_STOP_SETUP(s0)
	li	t0, 98 << 9 | 102		# high 102 + wait_high 98
	sw	t0, I2C_SCL_HIGH_PERIOD(s0)
	li	t0, 49
	sw	t0, I2C_SDA_HOLD(s0)
	li	t0, 99
	sw	t0, I2C_SDA_SAMPLE(s0)
	# the command: START, address + W and 0xAC 0x33 0x00 with their ACKs checked, STOP
	li	t0, ADDR << 1
	sw	t0, I2C_DATA(s0)
	li	t0, 0xAC
	sw	t0, I2C_DATA(s0)
	li	t0, 0x33
	sw	t0, I2C_DATA(s0)
	sw	zero, I2C_DATA(s0)
	li	t0, 6 << 11
	sw	t0, I2C_COMD0(s0)
	li	t0, 1 << 11 | 1 << 8 | 4
	sw	t0, I2C_COMD0 + 4(s0)
	li	t0, 2 << 11
	sw	t0, I2C_COMD0 + 8(s0)
	jal	run
	andi	a0, a0, 1 << 10
	bnez	a0, fail			# the command was not acknowledged
	# the read: START, address + R with its ACK checked, 6 bytes acknowledged,
	# the seventh not, STOP; again while the sensor is busy
read:
	li	t0, ADDR << 1 | 1
	sw	t0, I2C_DATA(s0)
	li	t0, 6 << 11
	sw	t0, I2C_COMD0(s0)
	li	t0, 1 << 11 | 1 << 8 | 1
	sw	t0, I2C_COMD0 + 4(s0)
	li	t0, 3 << 11 | 6
	sw	t0, I2C_COMD0 + 8(s0)
	li	t0, 3 << 11 | 1 << 10 | 1
	sw	t0, I2C_COMD0 + 12(s0)
	li	t0, 2 << 11
	sw	t0, I2C_COMD0 + 16(s0)
	jal	run
	lw	t1, 8(s3)
	addi	t1, t1, 1
	sw	t1, 8(s3)			# the tries
	andi	a0, a0, 1 << 10
	bnez	a0, fail
	li	t1, 7
1:	lw	a0, I2C_DATA(s0)
	sb	a0, 0(s3)
	addi	s3, s3, 1
	addi	t1, t1, -1
	bnez	t1, 1b
	addi	s3, s3, -7
	lbu	t0, 0(s3)
	andi	t0, t0, 0x80
	bnez	t0, read
	ebreak
fail:
	ebreak

# Starts the commands and waits for trans_complete; a0: INT_RAW at the end,
# which it clears.
run:
	li	t0, 1 << 5 | 1 << 4 | 0x20B	# trans_start, ms_mode
	sw	t0, I2C_CTR(s0)
1:	lw	a0, I2C_INT_RAW(s0)
	andi	t0, a0, 1 << 7
	beqz	t0, 1b
	li	t0, -1
	sw	t0, I2C_INT_CLR(s0)
	ret
