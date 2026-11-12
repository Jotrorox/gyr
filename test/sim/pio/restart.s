@ CLKDIV_RESTART and SM_RESTART (docs/sim_pio.md §6): machines 0 and 1 run
@ one program toggling GPIO6 and GPIO7 every 16 cycles, machine 1 from its
@ second instruction, enabled in one write with their dividers restarted:
@ exact anti-phase, so all 8 reads of DBG_PADOUT see the two bits differ
@ (r4 = 8). Machine 1's divider goes to 1.5 for a while (drift); then both
@ are stopped, machine 1 back at 1.0, a forced `jmp 0` on each, and one
@ CTRL write enables both with SM_RESTART and CLKDIV_RESTART: lockstep, the
@ bits never differ (r5 = 0). On machine 2, disabled: set x, 5; in x, 32;
@ SM_RESTART; push noblock gives 0 (the ISR cleared, r2), then mov isr, x;
@ push noblock gives 5 (X kept, r3). The core runs on the ring oscillator.
@    0: set pins, 1 [15]   111 01111 000 00001 = 0xef01
@    1: set pins, 0 [15]   111 01111 000 00000 = 0xef00   (wrap 1 -> 0)
	.include "rp2.inc"
	.include "pio.inc"
reset:
	ldr r1, =RESETS_IO_PADS | RESETS_PIO0
	bl unreset
	ldr r0, =IO_BANK0
	movs r1, #6
	str r1, [r0, #8 * 6 + 4]        @ GPIO6: PIO0
	str r1, [r0, #8 * 7 + 4]        @ GPIO7: PIO0
	ldr r7, =PIO0
	ldr r0, =0xef01
	str r0, [r7, #INSTR_MEM0]
	ldr r0, =0xef00
	str r0, [r7, #INSTR_MEM0 + 4]
	ldr r6, =PIO0 + SM0
	ldr r1, =1 << 12                @ wrap 1 -> 0
	ldr r2, =0xe081                 @ set pindirs, 1
	ldr r0, =(1 << 26) | (6 << 5)   @ SET_COUNT 1, SET_BASE 6
	str r0, [r6, #PINCTRL]
	str r1, [r6, #EXECCTRL]
	str r2, [r6, #INSTR]
	ldr r0, =(1 << 26) | (7 << 5)   @ machine 1: SET_BASE 7
	str r0, [r6, #0x18 + PINCTRL]
	str r1, [r6, #0x18 + EXECCTRL]
	str r2, [r6, #0x18 + INSTR]
	movs r0, #1                     @ jmp 1
	str r0, [r6, #0x18 + INSTR]
	ldr r0, =0x303                  @ enable 0 and 1, restart their dividers
	str r0, [r7, #CTRL]
	movs r4, #0
	bl count
	mov r8, r4
	ldr r0, =0x00018000             @ machine 1 at 1.5
	str r0, [r6, #0x18 + CLKDIV]
	movs r4, #100
1:	subs r4, #1
	bne 1b
	movs r0, #0
	str r0, [r7, #CTRL]             @ both stopped
	ldr r0, =0x00010000
	str r0, [r6, #0x18 + CLKDIV]
	movs r0, #0                     @ jmp 0
	str r0, [r6, #INSTR]
	str r0, [r6, #0x18 + INSTR]
	ldr r0, =0x333                  @ enable, SM_RESTART, CLKDIV_RESTART: 0 and 1
	str r0, [r7, #CTRL]
	movs r4, #0
	bl count
	mov r5, r4
	mov r4, r8
	@ machine 2: SM_RESTART clears the ISR, not X
	ldr r1, =0xe025                 @ set x, 5
	str r1, [r6, #0x30 + INSTR]
	ldr r1, =0x4020                 @ in x, 32
	str r1, [r6, #0x30 + INSTR]
	ldr r1, =0x333 | (1 << 6)       @ SM_RESTART 2, the others as they are
	str r1, [r7, #CTRL]
	ldr r1, =0x8000                 @ push noblock
	str r1, [r6, #0x30 + INSTR]
	ldr r2, [r7, #RXF0 + 8]
	ldr r1, =0xa0c1                 @ mov isr, x
	str r1, [r6, #0x30 + INSTR]
	ldr r1, =0x8000
	str r1, [r6, #0x30 + INSTR]
	ldr r3, [r7, #RXF0 + 8]
	bkpt 0

@ r4 += the reads of 8 that see GPIO6 and GPIO7 differ, spaced unevenly.
count:	movs r2, #8
1:	ldr r1, [r7, #PADOUT]
	lsrs r3, r1, #1
	eors r1, r3
	lsrs r1, #6
	movs r3, #1
	ands r1, r3
	adds r4, r1
	mov r3, r2
2:	subs r3, #1
	bne 2b
	subs r2, #1
	bne 1b
	bx lr
	.include "rp2end.inc"
