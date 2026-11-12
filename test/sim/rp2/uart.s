@ A UART echo on UART0 (docs/sim_rp2.md §8): clk_ref and clk_sys from the
@ 12 MHz crystal, clk_peri from clk_sys, UART0 at 115 200 baud (12 MHz /
@ (16 x (6 + 33/64)): 115 163), 8N1 without the FIFOs, TX on GPIO0 and RX
@ on GPIO1 (function 2); its receive interrupt echoes each byte.
	.include "rp2.inc"
reset:
	ldr r0, =XOSC
	movs r1, #1
	str r1, [r0, #0xc]
	ldr r1, =0xfabaa0
	str r1, [r0]
1:	ldr r1, [r0, #4]
	cmp r1, #0
	bge 1b
	ldr r0, =CLOCKS
	movs r1, #2
	str r1, [r0, #0x30]             @ clk_ref = xosc
	ldr r1, =0x800
	str r1, [r0, #0x48]             @ CLK_PERI_CTRL: enable, clk_sys
	ldr r0, =RESETS_RESET_CLR
	ldr r1, =(1 << 5) | (1 << 8) | (1 << 22)   @ io_bank0, pads_bank0, uart0
	str r1, [r0]
	ldr r0, =RESETS_RESET_DONE
2:	ldr r2, [r0]
	ands r2, r1
	cmp r2, r1
	bne 2b
	ldr r0, =IO_BANK0
	movs r1, #2
	str r1, [r0, #4]                @ GPIO0_CTRL: UART0 TX
	str r1, [r0, #12]               @ GPIO1_CTRL: UART0 RX
	ldr r5, =UART0
	movs r1, #6
	str r1, [r5, #0x24]             @ IBRD
	movs r1, #33
	str r1, [r5, #0x28]             @ FBRD
	movs r1, #0x60
	str r1, [r5, #0x2c]             @ LCR_H: 8 bits, no FIFO
	movs r1, #0x10
	str r1, [r5, #0x38]             @ IMSC: rxim
	ldr r1, =0x301
	str r1, [r5, #0x30]             @ CR: uarten, txe, rxe
	ldr r0, =NVIC_ISER
	ldr r1, =1 << 20
	str r1, [r0]                    @ UART0_IRQ
3:	wfi
	b 3b

irq20:
	ldr r1, [r5, #0x00]             @ DR: the byte, the interrupt goes
	str r1, [r5, #0x00]             @ DR: sent back
	bx lr
	.include "rp2end.inc"
