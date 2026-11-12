@ A tour of the RP2040 models' registers (docs/sim_rp2.md §3-§8), each
@ result stored at 0x20000000 + 4k for regs.sim, which says what the
@ datasheet makes each one. r4 is the store pointer, r7 the SIO.
	.include "rp2.inc"
	.macro save reg
	str \reg, [r4]
	adds r4, #4
	.endm
reset:
	ldr r4, =0x20000000
	ldr r7, =SIO
	@ 0, 1: XOSC: a bad enable value sets STATUS.badwrite, w1c clears it
	ldr r0, =XOSC
	ldr r1, =0x123aa0
	str r1, [r0]
	ldr r2, [r0, #4]
	save r2
	movs r1, #1
	lsls r1, #24
	str r1, [r0, #4]
	ldr r2, [r0, #4]
	save r2
	@ the crystal on (delay 1), COUNT down to 0 at its frequency
	movs r1, #1
	str r1, [r0, #0xc]
	ldr r1, =0xfabaa0
	str r1, [r0]
1:	ldr r1, [r0, #4]
	cmp r1, #0
	bge 1b
	movs r1, #0xff
	str r1, [r0, #0x1c]
2:	ldr r1, [r0, #0x1c]
	cmp r1, #0
	bne 2b
	@ 2: PLL_SYS out of reset, bypassed, powered down: not locked
	ldr r0, =RESETS_RESET_CLR
	ldr r1, =(1 << 12) | (1 << 5) | (1 << 8) | (1 << 21) | (1 << 22)
	str r1, [r0]
	ldr r0, =PLL_SYS
	ldr r1, =0x101
	str r1, [r0]
	ldr r2, [r0]
	save r2
	@ 3: PWR through the aliases: clear pd (+0x3000), flip postdivpd (+0x1000)
	ldr r0, =PLL_SYS + 0x3004
	movs r1, #1
	str r1, [r0]
	ldr r0, =PLL_SYS + 0x1004
	movs r1, #8
	str r1, [r0]
	ldr r0, =PLL_SYS
	ldr r2, [r0, #4]
	save r2
	@ 4, 5: WATCHDOG_SCRATCH0 keeps a word; REASON reads 0
	ldr r0, =0x40058000
	ldr r1, =0x12345678
	str r1, [r0, #0xc]
	ldr r2, [r0, #0xc]
	save r2
	ldr r2, [r0, #8]
	save r2
	@ 6, 7: CLK_GPOUT0_SELECTED reads 1; ENABLED0 what WAKE_EN0 enables
	ldr r0, =CLOCKS
	ldr r2, [r0, #8]
	save r2
	ldr r1, =CLOCKS + 0xb0
	ldr r2, [r1]
	save r2
	@ 8: a byte store to CLK_REF_DIV is replicated across the word
	movs r1, #2
	ldr r2, =CLOCKS + 0x35
	strb r1, [r2]
	ldr r2, [r0, #0x34]
	save r2
	ldr r1, =0x100
	str r1, [r0, #0x34]
	@ 9, 10, 11: TIMER: TIMEHW then TIMELW set the count; TIMELR latches
	@ TIMEHR; TIMERAWH reads without the latch (no ticks yet: TICK.cycles 0)
	ldr r0, =TIMER
	movs r1, #5
	str r1, [r0, #0]
	movs r1, #7
	str r1, [r0, #4]
	ldr r2, [r0, #0xc]
	save r2
	ldr r2, [r0, #8]
	save r2
	ldr r2, [r0, #0x24]
	save r2
	@ 12: INTF forces alarm 1's interrupt, INTS shows it under INTE
	movs r1, #0xf
	str r1, [r0, #0x38]
	movs r1, #2
	str r1, [r0, #0x3c]
	ldr r2, [r0, #0x40]
	save r2
	movs r1, #0
	str r1, [r0, #0x3c]
	@ 13, 14: ALARM1 arms; writing ARMED disarms (w1c)
	movs r1, #100
	str r1, [r0, #0x14]
	ldr r2, [r0, #0x20]
	save r2
	movs r1, #2
	str r1, [r0, #0x20]
	ldr r2, [r0, #0x20]
	save r2
	@ 15: PAUSE
	movs r1, #1
	str r1, [r0, #0x30]
	ldr r2, [r0, #0x30]
	save r2
	@ 16: PADS_BANK0_GPIO6 at reset: IE, drive 4 mA, pull-down, schmitt
	ldr r0, =PADS_BANK0
	ldr r2, [r0, #0x1c]
	save r2
	@ 17: GPIO6 forced out and high by OEOVER and OUTOVER with no function
	ldr r0, =IO_BANK0
	ldr r1, =0x331f
	str r1, [r0, #0x34]
	ldr r2, [r0, #0x30]             @ GPIO6_STATUS
	save r2
	@ 18: GPIO7's input inverted (INOVER): GPIO_IN has GPIO6 and GPIO7
	ldr r1, =0x10005
	str r1, [r0, #0x3c]
	ldr r2, [r7, #4]
	save r2
	@ 19: GPIO0's level_low flag through PROC0_INTE0: PROC0_INTS0
	ldr r3, =IO_BANK0 + 0x100
	movs r1, #1
	str r1, [r3]
	ldr r3, =IO_BANK0 + 0x120
	ldr r2, [r3]
	save r2
	ldr r3, =IO_BANK0 + 0x100
	movs r1, #0
	str r1, [r3]
	@ 20, 21, 22: UART0 at 6.5 MHz / (16 x 3.53125), 8E2 with the FIFOs:
	@ two bytes, FR busy, RIS's transmit level, PERIPHID0
	ldr r0, =CLOCKS
	ldr r1, =0x800
	str r1, [r0, #0x48]
	ldr r0, =IO_BANK0
	movs r1, #2
	str r1, [r0, #4]                @ GPIO0: UART0 TX
	ldr r0, =UART0
	movs r1, #3
	str r1, [r0, #0x24]
	movs r1, #34
	str r1, [r0, #0x28]
	movs r1, #0x7e
	str r1, [r0, #0x2c]
	ldr r1, =0x301
	str r1, [r0, #0x30]
	movs r1, #0x41
	str r1, [r0]
	movs r1, #0x42
	str r1, [r0]
	ldr r2, [r0, #0x18]
	save r2
	ldr r2, [r0, #0x3c]
	save r2
	ldr r1, =UART0 + 0xfe0
	ldr r2, [r1]
	save r2
	@ 23: FR when both frames are out
3:	ldr r2, [r0, #0x18]
	lsls r1, r2, #28
	bmi 3b
	save r2
	@ 24: GPIO_HI_OUT through its SET register
	movs r1, #0x3f
	str r1, [r7, #0x34]
	ldr r2, [r7, #0x30]
	save r2
	@ 25, 26: an empty FIFO read sets FIFO_ST.roe; writing it clears it
	ldr r1, [r7, #0x58]
	ldr r2, [r7, #0x50]
	save r2
	movs r1, #8
	str r1, [r7, #0x50]
	ldr r2, [r7, #0x50]
	save r2
	@ 27: IO_BANK0 back into reset (the set alias): GPIO6 let go
	ldr r0, =RESETS_RESET + 0x2000
	movs r1, #1 << 5
	str r1, [r0]
	ldr r0, =RESETS_RESET_DONE
	ldr r2, [r0]
	movs r1, #1 << 5
	ands r2, r1
	save r2
	bkpt 0
	.include "rp2end.inc"
