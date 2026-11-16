# Blink for an ESP32-C3 SuperMini (LED on GPIO8), by hand: the application
# test/hw/esp32c3/blink.sh flashes until Mote has a backend for the part
# (docs/esp.md §11). Espressif's second-stage bootloader loads this one
# segment into IRAM at 0x40380000 and jumps to it.
#
# Assembled once by test/hw/esp32c3/assemble.sh (LLVM); blink.text.bin is
# committed. Register addresses: the ESP32-C3 Technical Reference Manual
# (GPIO, IO MUX, timer group 0) and esptool's targets/esp32c3.py (the RTC
# and super watchdogs). Not yet run on a board.

	.section .text
	.globl _start
_start:
	# the RTC watchdog, which the bootloader leaves running for the
	# application to feed: key, config 0, lock
	li	t0, 0x60008000
	li	t1, 0x50D83AA1
	sw	t1, 0xA8(t0)		# RTC_CNTL_WDTWPROTECT
	sw	zero, 0x90(t0)		# RTC_CNTL_WDTCONFIG0
	sw	zero, 0xA8(t0)
	# the super watchdog feeds itself: key, AUTO_FEED_EN (bit 31), lock
	li	t1, 0x8F1D312A
	sw	t1, 0xB0(t0)		# RTC_CNTL_SWD_WPROTECT
	lw	t2, 0xAC(t0)		# RTC_CNTL_SWD_CONF
	li	t1, 0x80000000
	or	t2, t2, t1
	sw	t2, 0xAC(t0)
	sw	zero, 0xB0(t0)
	# timer group 0's watchdog: key, config 0, lock
	li	t0, 0x6001F000
	li	t1, 0x50D83AA1
	sw	t1, 0x64(t0)		# TIMG_WDTWPROTECT
	sw	zero, 0x48(t0)		# TIMG_WDTCONFIG0
	sw	zero, 0x64(t0)
	# GPIO8: the pad's function 1 (GPIO), drive strength 2
	li	t0, 0x60009000
	li	t1, 0x1800
	sw	t1, 0x24(t0)		# IO_MUX_GPIO8
	# its output from GPIO_OUT (signal 128), and enabled
	li	t0, 0x60004000
	li	t1, 0x80
	sw	t1, 0x574(t0)		# GPIO_FUNC8_OUT_SEL_CFG
	li	t1, 0x100
	sw	t1, 0x24(t0)		# GPIO_ENABLE_W1TS
loop:
	sw	t1, 0x08(t0)		# GPIO_OUT_W1TS: the LED off (it is wired to 3V3)
	jal	delay
	sw	t1, 0x0C(t0)		# GPIO_OUT_W1TC: on
	jal	delay
	j	loop

# about half a second at 20 MHz, less at the faster clocks
delay:
	li	t2, 2500000
1:	addi	t2, t2, -1
	bnez	t2, 1b
	ret
