@ A TIMER alarm interrupt every 100 us (docs/sim_rp2.md §7): the crystal
@ (startup delay 1, 256 of its cycles) as clk_ref and clk_sys at 12 MHz,
@ the watchdog's tick every 12 cycles of clk_ref, TIMER, the IO bank and
@ the pads out of reset; ALARM0 armed 100 us ahead, its interrupt enabled
@ in TIMER_INTE and the NVIC; the core sleeps in wfi. The handler clears
@ INTR, toggles GPIO25 and arms ALARM0 100 us after its last match.
	.include "rp2.inc"
reset:
	ldr r0, =XOSC
	movs r1, #1
	str r1, [r0, #0xc]              @ STARTUP.delay = 1
	ldr r1, =0xfabaa0
	str r1, [r0]
1:	ldr r1, [r0, #4]
	cmp r1, #0
	bge 1b
	ldr r0, =CLOCKS
	movs r1, #2
	str r1, [r0, #0x30]             @ clk_ref = xosc; clk_sys = clk_ref
	ldr r0, =WATCHDOG_TICK
	ldr r1, =0x200 | 12
	str r1, [r0]
	ldr r0, =RESETS_RESET_CLR
	ldr r1, =(1 << 5) | (1 << 8) | (1 << 21)   @ io_bank0, pads_bank0, timer
	str r1, [r0]
	ldr r0, =IO_BANK0 + 8 * 25 + 4
	movs r1, #5
	str r1, [r0]
	ldr r7, =SIO
	ldr r6, =1 << 25
	str r6, [r7, #0x24]             @ GPIO_OE_SET
	ldr r5, =TIMER
	ldr r1, [r5, #0x0c]             @ TIMELR
	adds r1, #100
	str r1, [r5, #0x10]             @ ALARM0: armed
	movs r1, #1
	str r1, [r5, #0x38]             @ INTE.alarm_0
	ldr r0, =NVIC_ISER
	str r1, [r0]                    @ TIMER_IRQ_0
2:	wfi
	b 2b

irq0:
	movs r1, #1
	str r1, [r5, #0x34]             @ INTR: clear alarm_0 (w1c)
	str r6, [r7, #0x1c]             @ GPIO_OUT_XOR
	ldr r1, [r5, #0x10]
	adds r1, #100
	str r1, [r5, #0x10]             @ ALARM0 + 100: armed again
	bx lr
	.include "rp2end.inc"
