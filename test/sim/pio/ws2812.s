@ A WS2812 program on PIO0's state machine 0 driving GPIO16 (docs/sim_pio.md
@ §10), loaded through the registers the way pico-sdk's
@ ws2812_program_init and pio_sm_init do: the four words into INSTR_MEM0..3,
@ the pin's direction by a forced `set pindirs, 1` (PINCTRL set for it
@ alone), the configuration, CLKDIV 15.625 (an 8 MHz machine clock from the
@ 125 MHz clk_sys, 10 cycles a bit: 800 kHz), SM_RESTART and
@ CLKDIV_RESTART, a forced `jmp 0`, SM_ENABLE. Then two 24-bit words
@ through TXF0 (shifted left by 8, autopull at 24), 80 us apart, so the FIFO
@ runs empty between them and the machine stalls with the line low.
@
@ The word at 0x20000100 picks the program (a script's `at 0us: mem`):
@ 0: the concept's WS2812 body (doc §"Programmable state machines") lowered
@    by hand, side-set 1 optional (SIDESET_COUNT 2, SIDE_EN), 3 delay bits:
@      0: out x, 1     side 0       011 10000 001 00001 = 0x7021
@      1: nop          side 1 [2]   101 11010 010 00 010 = 0xba42
@      2: mov pins, x         [3]   101 00011 000 00 001 = 0xa301
@      3: nop          side 0 [1]   101 10001 010 00 010 = 0xb142
@    high from cycle 1 to 3 (0: 3 cycles, 375 ns) or to 7 (1: 7, 875 ns);
@ 1: pico-sdk's ws2812.pio, side-set 1 (SIDESET_COUNT 1), 4 delay bits,
@    T1 = 2, T2 = 5, T3 = 3:
@      0: out x, 1     side 0 [2]   011 00010 001 00001 = 0x6221
@      1: jmp !x, 3    side 1 [1]   000 10001 001 00011 = 0x1123
@      2: jmp 0        side 1 [4]   000 10100 000 00000 = 0x1400
@      3: nop          side 0 [4]   101 00100 010 00 010 = 0xa442
@    high for T1 = 2 cycles (250 ns) or T1 + T2 = 7 (875 ns).
	.include "rp2.inc"
	.include "pio.inc"
reset:
	bl clock_init
	ldr r1, =RESETS_IO_PADS | RESETS_PIO0
	bl unreset
	ldr r0, =IO_BANK0 + 8 * 16 + 4  @ GPIO16_CTRL
	movs r1, #6                     @ funcsel: PIO0
	str r1, [r0]
	ldr r0, =0x20000100
	ldr r0, [r0]
	lsls r0, #5
	adr r5, variants
	adds r5, r0                     @ the program's 32 bytes
	ldr r7, =PIO0
	ldr r6, =PIO0 + SM0
	ldr r0, [r5, #0]
	str r0, [r7, #INSTR_MEM0]
	ldr r0, [r5, #4]
	str r0, [r7, #INSTR_MEM0 + 4]
	ldr r0, [r5, #8]
	str r0, [r7, #INSTR_MEM0 + 8]
	ldr r0, [r5, #12]
	str r0, [r7, #INSTR_MEM0 + 12]
	ldr r0, =(1 << 26) | (16 << 5)  @ SET_COUNT 1, SET_BASE 16
	str r0, [r6, #PINCTRL]
	ldr r0, =0xe081                 @ set pindirs, 1
	str r0, [r6, #INSTR]
	ldr r0, [r5, #16]
	str r0, [r6, #PINCTRL]
	ldr r0, [r5, #20]
	str r0, [r6, #EXECCTRL]
	ldr r0, [r5, #24]
	str r0, [r6, #SHIFTCTRL]
	ldr r0, =(15 << 16) | (160 << 8)
	str r0, [r6, #CLKDIV]
	ldr r0, =0x110                  @ SM_RESTART, CLKDIV_RESTART
	str r0, [r7, #CTRL]
	movs r0, #0                     @ jmp 0
	str r0, [r6, #INSTR]
	movs r0, #1                     @ SM_ENABLE
	str r0, [r7, #CTRL]
	ldr r0, =0xa5c30f00
	str r0, [r7, #TXF0]
	ldr r2, =2500                   @ 2500 turns of 4 cycles: 80 us
1:	subs r2, #1
	nop
	bne 1b
	ldr r0, =0x5a3c9600
	str r0, [r7, #TXF0]
2:	wfi
	b 2b
	.align 2
variants:
	.word 0x7021, 0xba42, 0xa301, 0xb142
	.word 0x44104210                @ PINCTRL: SIDESET_COUNT 2, SET 16/1, OUT 16/1, side-set 16
	.word 0x40003000                @ EXECCTRL: SIDE_EN, wrap 3 -> 0
	.word 0x70060000                @ SHIFTCTRL: FJOIN_TX, PULL_THRESH 24, OUT left, autopull
	.word 0
	.word 0x6221, 0x1123, 0x1400, 0xa442
	.word 0x24004200                @ PINCTRL: SIDESET_COUNT 1, SET 16/1, side-set 16
	.word 0x00003000                @ EXECCTRL: wrap 3 -> 0
	.word 0x70060000
	.word 0
	.include "rp2end.inc"
