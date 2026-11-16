# UART0 on the ESP32-C3 (docs/sim_esp.md §5): "hi\n" out of GPIO21, UART0's
# TXD through the IO MUX as the part comes up, at 115200 baud from the 80
# MHz APB clock; then the byte that arrives on GPIO20 is sent back.
# march: rv32imc_zicsr
	.include "esp32c3.inc"
	.globl	_start
_start:
	li	s0, UART0
	li	t0, 0x03100000		# the clocks on, sclk_sel 1: the APB clock, undivided
	sw	t0, UART_CLK_CONF(s0)
	li	t0, 694 | 7 << 20	# 80 MHz / 115200 = 694 + 7/16
	sw	t0, UART_CLKDIV(s0)
	la	s1, text
1:	lbu	a0, 0(s1)
	beqz	a0, 2f
	sw	a0, UART_FIFO(s0)
	addi	s1, s1, 1
	j	1b
2:	lw	a0, UART_STATUS(s0)	# rxfifo_cnt
	andi	a0, a0, 0x3ff
	beqz	a0, 2b
	lw	a0, UART_FIFO(s0)
	li	t0, 1 << 14
	sw	t0, UART_INT_CLR(s0)	# tx_done of the text
	sw	a0, UART_FIFO(s0)
3:	lw	a0, UART_INT_RAW(s0)	# tx_done: the last stop bit is out
	srli	a0, a0, 14
	andi	a0, a0, 1
	beqz	a0, 3b
	lw	a1, UART_STATUS(s0)
	li	s2, DRAM
	sw	a1, 0(s2)
	ebreak
text:	.asciz	"hi\n"
