@ What the RP2040's models refuse (docs/sim_rp2.md §3, §10), one case per
@ run: the word at 0x20000100 (a script's `at 0us: mem`) picks it.
@ 0: UART0 while it is held in reset; 1: SIO_INTERP0_ACCUM0, which no
@ model implements; 2: DMA, a block without a model; 3: the divider's
@ quotient before it is ready; 4: clk_sys switched to PLL_SYS while the
@ PLL is powered down; 5: a pin given to PWM (function 4), which has no model.
	.include "rp2.inc"
reset:
	ldr r0, =0x20000100
	ldr r0, [r0]
	lsls r0, #2
	adr r1, cases
	ldr r0, [r1, r0]
	bx r0
	.align 2
cases:	.word c0 + 1, c1 + 1, c2 + 1, c3 + 1, c4 + 1, c5 + 1
c0:	ldr r0, =UART0
	ldr r1, [r0, #0x18]             @ UART0_FR
	bkpt 0
c1:	ldr r0, =SIO
	adds r0, #0x80
	ldr r1, [r0]                    @ SIO_INTERP0_ACCUM0
	bkpt 0
c2:	ldr r0, =0x50000000
	ldr r1, [r0]                    @ DMA_CH0_READ_ADDR
	bkpt 0
c3:	ldr r0, =SIO
	movs r1, #9
	str r1, [r0, #0x60]
	str r1, [r0, #0x64]
	ldr r2, [r0, #0x70]             @ DIV_QUOTIENT, 1 cycle later
	bkpt 0
c4:	ldr r0, =CLOCKS
	movs r1, #1
	str r1, [r0, #0x3c]             @ CLK_SYS_CTRL: aux, PLL_SYS (off)
	bkpt 0
c5:	ldr r0, =RESETS_RESET_CLR
	ldr r1, =1 << 5
	str r1, [r0]
	ldr r0, =IO_BANK0
	movs r1, #4
	str r1, [r0, #4]                @ GPIO0_CTRL: PWM
	bkpt 0
	.include "rp2end.inc"
