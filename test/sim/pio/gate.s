@ A PIO block's pins reach a pad only where IO_BANK0 selects it (docs/sim_pio.md
@ §7): PIO0's machine 0, disabled, drives GPIO8 and GPIO9 high by forced
@ `set pindirs, 3` and `set pins, 3`; the core reads SIO_GPIO_IN (masked to
@ the two pins) as the functions change: GPIO8 the SIO (not enabled), GPIO9
@ PIO0 (r8 = 0x200); GPIO8 PIO0 too (r9 = 0x300); GPIO9 PIO1, which drives
@ nothing (r10 = 0x100); PIO1's machine 0 drives GPIO9 high (r11 = 0x300);
@ PIO0 back into reset drives nothing (r12 = 0x200). An undriven pin reads
@ low through its pad's pull-down.
@ The word at 0x20000100 picks the run: 0 that; 1 machine 0 enabled on the
@ reserved word 0xa024 (MOV from source 4); 2 a load from TXF0.
	.include "rp2.inc"
	.include "pio.inc"
reset:
	ldr r1, =RESETS_IO_PADS | RESETS_PIO0 | RESETS_PIO1
	bl unreset
	ldr r7, =PIO0
	ldr r6, =PIO0 + SM0
	ldr r0, =0x20000100
	ldr r0, [r0]
	cmp r0, #1
	beq reserved
	cmp r0, #2
	beq wo
	ldr r0, =(2 << 26) | (8 << 5)   @ SET_COUNT 2, SET_BASE 8
	str r0, [r6, #PINCTRL]
	ldr r0, =0xe083                 @ set pindirs, 3
	str r0, [r6, #INSTR]
	ldr r0, =0xe003                 @ set pins, 3
	str r0, [r6, #INSTR]
	ldr r5, =IO_BANK0
	ldr r4, =SIO
	ldr r3, =0x300
	movs r0, #5
	str r0, [r5, #8 * 8 + 4]        @ GPIO8: SIO
	movs r0, #6
	str r0, [r5, #8 * 9 + 4]        @ GPIO9: PIO0
	ldr r0, [r4, #4]                @ GPIO_IN
	ands r0, r3
	mov r8, r0
	movs r0, #6
	str r0, [r5, #8 * 8 + 4]        @ GPIO8: PIO0
	ldr r0, [r4, #4]
	ands r0, r3
	mov r9, r0
	movs r0, #7
	str r0, [r5, #8 * 9 + 4]        @ GPIO9: PIO1
	ldr r0, [r4, #4]
	ands r0, r3
	mov r10, r0
	ldr r1, =PIO1 + SM0
	ldr r0, =(1 << 26) | (9 << 5)   @ SET_COUNT 1, SET_BASE 9
	str r0, [r1, #PINCTRL]
	ldr r0, =0xe081                 @ set pindirs, 1
	str r0, [r1, #INSTR]
	ldr r0, =0xe001                 @ set pins, 1
	str r0, [r1, #INSTR]
	ldr r0, [r4, #4]
	ands r0, r3
	mov r11, r0
	ldr r1, =RESETS_RESET + 0x2000  @ the set alias
	ldr r0, =RESETS_PIO0
	str r0, [r1]
	ldr r0, [r4, #4]
	ands r0, r3
	mov r12, r0
	bkpt 0

reserved:
	ldr r0, =0xa024
	str r0, [r7, #INSTR_MEM0]
	movs r0, #1
	str r0, [r7, #CTRL]
1:	b 1b

wo:	ldr r0, [r7, #TXF0]
	bkpt 0
	.include "rp2end.inc"
