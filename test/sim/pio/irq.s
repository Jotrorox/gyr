@ Two state machines of PIO0 in an IRQ handshake (docs/sim_pio.md §10):
@ machine 0 raises flag 0 and waits for it to drop (IRQ wait), toggling
@ GPIO2 between rounds; machine 1 waits for the flag (WAIT 1 IRQ clears
@ it), pulses GPIO3, counts X down and pushes it (PUSH block). Once its RX
@ FIFO is full machine 1 stalls on the push, so machine 0 stalls in its
@ IRQ wait; the core reads the four words, which lets them run on until
@ the FIFO is full again. At 125 MHz, CLKDIV 1:
@    0: set pins, 1        111 00000 000 00001 = 0xe001
@    1: irq wait 0         110 00000 0 0 1 00000 = 0xc020
@    2: set pins, 0        111 00000 000 00000 = 0xe000
@    3: irq wait 0         0xc020                 (wrap 3 -> 0)
@    4: wait 1 irq 0       001 00000 1 10 00000 = 0x20c0
@    5: set pins, 1 [3]    111 00011 000 00001 = 0xe301
@    6: set pins, 0        0xe000
@    7: jmp x--, 8         000 00000 010 01000 = 0x0048
@    8: mov isr, x         101 00000 110 00 001 = 0xa0c1
@    9: push block         100 00000 0 0 1 00000 = 0x8020   (wrap 9 -> 4)
@ r0..r3: the four words; r4: FLEVEL at the end; r5, r6: the machines' PCs.
	.include "rp2.inc"
	.include "pio.inc"
reset:
	bl clock_init
	ldr r1, =RESETS_IO_PADS | RESETS_PIO0
	bl unreset
	ldr r0, =IO_BANK0
	movs r1, #6                     @ PIO0
	str r1, [r0, #8 * 2 + 4]        @ GPIO2_CTRL
	str r1, [r0, #8 * 3 + 4]        @ GPIO3_CTRL
	ldr r7, =PIO0
	adr r5, prog
	movs r4, #0
1:	ldr r0, [r5, r4]
	adds r1, r7, r4
	str r0, [r1, #INSTR_MEM0]
	adds r4, #4
	cmp r4, #40
	bne 1b
	ldr r6, =PIO0 + SM0
	ldr r0, =(1 << 26) | (2 << 5)   @ SET_COUNT 1, SET_BASE 2
	str r0, [r6, #PINCTRL]
	ldr r0, =3 << 12                @ wrap 3 -> 0
	str r0, [r6, #EXECCTRL]
	ldr r0, =0xe081                 @ set pindirs, 1
	str r0, [r6, #INSTR]
	ldr r0, =(1 << 26) | (3 << 5)   @ machine 1: SET_BASE 3
	str r0, [r6, #0x18 + PINCTRL]
	ldr r0, =(9 << 12) | (4 << 7)   @ wrap 9 -> 4
	str r0, [r6, #0x18 + EXECCTRL]
	ldr r0, =0xe081
	str r0, [r6, #0x18 + INSTR]
	movs r0, #4                     @ jmp 4
	str r0, [r6, #0x18 + INSTR]
	movs r0, #3
	str r0, [r7, #CTRL]             @ both enabled at once
	movs r2, #250
2:	subs r2, #1
	nop
	bne 2b
	ldr r0, [r7, #RXF0 + 4]
	ldr r1, [r7, #RXF0 + 4]
	ldr r2, [r7, #RXF0 + 4]
	ldr r3, [r7, #RXF0 + 4]
	movs r4, #250
3:	subs r4, #1
	nop
	bne 3b
	ldr r4, [r7, #FLEVEL]
	ldr r5, [r6, #ADDR]
	ldr r6, [r6, #0x18 + ADDR]
	bkpt 0
	.align 2
prog:	.word 0xe001, 0xc020, 0xe000, 0xc020, 0x20c0, 0xe301, 0xe000, 0x0048, 0xa0c1, 0x8020
	.include "rp2end.inc"
