# The USB-Serial-JTAG port on the ESP32-C3 (docs/sim_esp.md §8): "log\n"
# written to the IN endpoint and flushed, then the byte the host sends is
# written back and flushed.
# march: rv32imc_zicsr
	.include "esp32c3.inc"
	.globl	_start
_start:
	li	s0, USB_DEVICE
	la	s1, text
1:	lbu	a0, 0(s1)
	beqz	a0, 2f
3:	lw	t0, USB_EP1_CONF(s0)	# serial_in_ep_data_free
	andi	t0, t0, 2
	beqz	t0, 3b
	sw	a0, USB_EP1(s0)
	addi	s1, s1, 1
	j	1b
2:	li	t1, 1
	sw	t1, USB_EP1_CONF(s0)	# wr_done: the packet goes
4:	lw	t0, USB_EP1_CONF(s0)	# serial_out_ep_data_avail
	andi	t0, t0, 4
	beqz	t0, 4b
	lw	a0, USB_EP1(s0)
	sw	a0, USB_EP1(s0)
	sw	t1, USB_EP1_CONF(s0)
	ebreak
text:	.asciz	"log\n"
