@ The PIO test programs' common part (docs/sim_pio.md §10), after rp2.inc:
@ the PIO blocks' registers (datasheet §3.7), and two subroutines.
@ clock_init is clocks.s's sequence (docs/sim_rp2.md §4): the crystal,
@ PLL_SYS at 12 MHz x 125 / 6 / 2, clk_sys from it at 125 MHz, the time
@ base, so a clk_sys cycle is a cycle of time; it clobbers r0-r2.
@ unreset takes RESETS_RESET bits in r1 out of reset and waits for
@ RESET_DONE; it clobbers r0 and r2.
	.equ PIO0, 0x50200000
	.equ PIO1, 0x50300000
	.equ CTRL, 0x000
	.equ FSTAT, 0x004
	.equ FDEBUG, 0x008
	.equ FLEVEL, 0x00c
	.equ TXF0, 0x010
	.equ RXF0, 0x020
	.equ IRQ, 0x030
	.equ IRQ_FORCE, 0x034
	.equ SYNC_BYPASS, 0x038
	.equ PADOUT, 0x03c
	.equ PADOE, 0x040
	.equ CFGINFO, 0x044
	.equ INSTR_MEM0, 0x048
	.equ SM0, 0x0c8                         @ SMn at SM0 + 0x18 n:
	.equ CLKDIV, 0x00                       @   + CLKDIV, EXECCTRL, ...
	.equ EXECCTRL, 0x04
	.equ SHIFTCTRL, 0x08
	.equ ADDR, 0x0c
	.equ INSTR, 0x10
	.equ PINCTRL, 0x14
	.equ INTR, 0x128
	.equ IRQ0_INTE, 0x12c
	.equ IRQ0_INTS, 0x134
	.equ IRQ1_INTE, 0x138
	.equ IRQ1_INTS, 0x140
	.equ RESETS_IO_PADS, (1 << 5) | (1 << 8)
	.equ RESETS_PIO0, 1 << 10
	.equ RESETS_PIO1, 1 << 11

	.thumb_func
clock_init:
	ldr r0, =XOSC
	ldr r1, =0xaa0
	str r1, [r0]                    @ CTRL.freq_range
	movs r1, #47
	str r1, [r0, #0xc]              @ STARTUP.delay
	ldr r1, =0xfabaa0
	str r1, [r0]                    @ CTRL.enable
1:	ldr r1, [r0, #4]                @ STATUS.stable
	cmp r1, #0
	bge 1b
	ldr r0, =CLOCKS
	movs r1, #2
	str r1, [r0, #0x30]             @ CLK_REF_CTRL.src = xosc
2:	ldr r1, [r0, #0x38]
	cmp r1, #4
	bne 2b
	ldr r0, =RESETS_RESET_CLR
	ldr r1, =1 << 12                @ pll_sys
	str r1, [r0]
	ldr r0, =RESETS_RESET_DONE
3:	ldr r2, [r0]
	tst r2, r1
	beq 3b
	ldr r0, =PLL_SYS
	movs r1, #1
	str r1, [r0]                    @ CS.refdiv = 1
	movs r1, #125
	str r1, [r0, #8]                @ FBDIV_INT
	movs r1, #0x0c
	str r1, [r0, #4]                @ PWR: pd, vcopd off
4:	ldr r1, [r0]                    @ CS.lock
	cmp r1, #0
	bge 4b
	ldr r1, =(6 << 16) | (2 << 12)
	str r1, [r0, #0xc]              @ PRIM
	movs r1, #0x04
	str r1, [r0, #4]                @ PWR: postdivpd off
	ldr r0, =CLOCKS
	movs r1, #0
	str r1, [r0, #0x3c]             @ auxsrc pll_sys
	movs r1, #1
	str r1, [r0, #0x3c]             @ src aux
5:	ldr r1, [r0, #0x44]
	cmp r1, #2
	bne 5b
	bx lr

	.thumb_func
unreset:
	ldr r0, =RESETS_RESET_CLR
	str r1, [r0]
	ldr r0, =RESETS_RESET_DONE
1:	ldr r2, [r0]
	ands r2, r1
	cmp r2, r1
	bne 1b
	bx lr
	.ltorg
