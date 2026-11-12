@ The startup's clock sequence, clock_init() of the RP2040's manifest,
@ step for step (docs/sim_rp2.md §4): the crystal on and stable, clk_ref
@ from it, PLL_SYS out of reset and locked at 12 MHz x 125 / 6 / 2, clk_sys
@ from the PLL, clk_peri from clk_sys, the watchdog's tick at 1 us. GPIO25
@ is toggled before and after, so the VCD shows the core's clock change.
	.include "rp2.inc"
reset:
	ldr r0, =RESETS_RESET_CLR
	ldr r1, =(1 << 5) | (1 << 8)
	str r1, [r0]
	ldr r0, =IO_BANK0 + 8 * 25 + 4
	movs r1, #5
	str r1, [r0]
	ldr r7, =SIO
	ldr r6, =1 << 25
	str r6, [r7, #0x24]             @ GPIO_OE_SET
	bl blink                        @ at 6.5 MHz
	@ XOSC_CTRL.freq_range = 0xAA0; STARTUP.delay = 47; CTRL.enable = 0xFAB
	ldr r0, =XOSC
	ldr r1, =0xaa0
	str r1, [r0]
	movs r1, #47
	str r1, [r0, #0xc]
	ldr r1, =0xfabaa0
	str r1, [r0]
1:	ldr r1, [r0, #4]                @ STATUS.stable
	cmp r1, #0
	bge 1b
	ldr r0, =CLOCKS
	movs r1, #0
	str r1, [r0, #0x3c]             @ CLK_SYS_CTRL.src = clk_ref
2:	ldr r1, [r0, #0x44]
	cmp r1, #1
	bne 2b
	movs r1, #2
	str r1, [r0, #0x30]             @ CLK_REF_CTRL.src = xosc
3:	ldr r1, [r0, #0x38]
	cmp r1, #4
	bne 3b
	ldr r0, =RESETS_RESET_CLR
	ldr r1, =1 << 12                @ pll_sys
	str r1, [r0]
	ldr r0, =RESETS_RESET_DONE
4:	ldr r2, [r0]
	tst r2, r1
	beq 4b
	ldr r0, =PLL_SYS
	movs r1, #1
	str r1, [r0]                    @ CS.refdiv = 1
	movs r1, #125
	str r1, [r0, #8]                @ FBDIV_INT
	movs r1, #0x0c
	str r1, [r0, #4]                @ PWR: pd, vcopd off
5:	ldr r1, [r0]                    @ CS.lock
	cmp r1, #0
	bge 5b
	ldr r1, =(6 << 16) | (2 << 12)
	str r1, [r0, #0xc]              @ PRIM
	movs r1, #0x04
	str r1, [r0, #4]                @ PWR: postdivpd off
	ldr r0, =CLOCKS
	movs r1, #0
	str r1, [r0, #0x3c]             @ auxsrc pll_sys
	movs r1, #1
	str r1, [r0, #0x3c]             @ src aux
6:	ldr r1, [r0, #0x44]
	cmp r1, #2
	bne 6b
	ldr r1, =0x800
	str r1, [r0, #0x48]             @ CLK_PERI_CTRL: enable, clk_sys
	ldr r0, =WATCHDOG_TICK
	ldr r1, =0x200 | 12
	str r1, [r0]
	bl blink                        @ at 125 MHz
	bkpt 0

@ GPIO25 high for 100 iterations of a 4-cycle loop, then low.
blink:
	str r6, [r7, #0x14]             @ GPIO_OUT_SET
	movs r2, #100
7:	subs r2, #1
	nop
	bne 7b
	str r6, [r7, #0x18]             @ GPIO_OUT_CLR
	bx lr
	.include "rp2end.inc"
