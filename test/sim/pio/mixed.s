@ The program's pins beside the core's (docs/sim_pio.md §2, docs/sim_cm.md
@ §8): PIO0's machine 0 toggles GPIO16 every 7 cycles (set pins, 1 [6];
@ set pins, 0 [6]; CLKDIV 1, clk_sys 125 MHz) while the core toggles GPIO25
@ every 6 cycles by stores to its IO_BANK0 control register's xor alias
@ (OUTOVER low <-> high: an APB store of 3 cycles, subs 1, bne 2). Many of
@ the PIO's edges fall inside a store; each must stay at its own cycle,
@ and each of the core's at the end of its store.
@    0: set pins, 1 [6]   111 00110 000 00001 = 0xe601
@    1: set pins, 0 [6]   111 00110 000 00000 = 0xe600   (wrap 1 -> 0)
	.include "rp2.inc"
	.include "pio.inc"
reset:
	bl clock_init
	ldr r1, =RESETS_IO_PADS | RESETS_PIO0
	bl unreset
	ldr r0, =IO_BANK0 + 8 * 16 + 4  @ GPIO16: PIO0
	movs r1, #6
	str r1, [r0]
	ldr r0, =IO_BANK0 + 8 * 25 + 4
	ldr r1, =5 | (2 << 8) | (3 << 12)   @ GPIO25: SIO, OUTOVER low, OEOVER on
	str r1, [r0]
	ldr r7, =PIO0
	ldr r0, =0xe601
	str r0, [r7, #INSTR_MEM0]
	ldr r0, =0xe600
	str r0, [r7, #INSTR_MEM0 + 4]
	ldr r6, =PIO0 + SM0
	ldr r0, =(1 << 26) | (16 << 5)  @ SET_COUNT 1, SET_BASE 16
	str r0, [r6, #PINCTRL]
	ldr r0, =1 << 12                @ wrap 1 -> 0
	str r0, [r6, #EXECCTRL]
	ldr r0, =0xe081                 @ set pindirs, 1
	str r0, [r6, #INSTR]
	movs r0, #1
	str r0, [r7, #CTRL]
	ldr r0, =IO_BANK0 + 0x1000 + 8 * 25 + 4   @ GPIO25_CTRL, xor alias
	ldr r1, =1 << 8                 @ OUTOVER 2 <-> 3
	movs r2, #100
1:	str r1, [r0]
	subs r2, #1
	bne 1b
	movs r0, #0
	str r0, [r7, #CTRL]
	bkpt 0
	.include "rp2end.inc"
