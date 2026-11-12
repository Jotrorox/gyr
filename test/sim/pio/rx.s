@ A receiving program on PIO0's machine 0 (docs/sim_pio.md §10): a clock
@ on GPIO4 and data on GPIO5, both driven by the script; the machine waits
@ for each rising edge and shifts the data pin in (IN_BASE 5), shifting
@ left with autopush at 8 bits, so each byte reaches the RX FIFO MSB first.
@ The core polls FSTAT.RXEMPTY and reads RXF0 twice.
@    0: wait 0 gpio 4   001 00000 0 00 00100 = 0x2004
@    1: wait 1 gpio 4   001 00000 1 00 00100 = 0x2084
@    2: in pins, 1      010 00000 000 00001 = 0x4001   (wrap 2 -> 0)
@ r4, r5: the bytes; r3: FDEBUG at the end.
	.include "rp2.inc"
	.include "pio.inc"
reset:
	bl clock_init
	ldr r1, =RESETS_IO_PADS | RESETS_PIO0
	bl unreset
	ldr r7, =PIO0
	ldr r0, =0x2004
	str r0, [r7, #INSTR_MEM0]
	ldr r0, =0x2084
	str r0, [r7, #INSTR_MEM0 + 4]
	ldr r0, =0x4001
	str r0, [r7, #INSTR_MEM0 + 8]
	ldr r6, =PIO0 + SM0
	ldr r0, =5 << 15                @ IN_BASE 5
	str r0, [r6, #PINCTRL]
	ldr r0, =2 << 12                @ wrap 2 -> 0
	str r0, [r6, #EXECCTRL]
	ldr r0, =(8 << 20) | (1 << 19) | (1 << 16)   @ PUSH_THRESH 8, IN left, autopush
	str r0, [r6, #SHIFTCTRL]
	movs r0, #1
	str r0, [r7, #CTRL]
	bl byte
	mov r4, r0
	bl byte
	mov r5, r0
	ldr r3, [r7, #FDEBUG]
	bkpt 0

byte:	ldr r1, =1 << 8                 @ FSTAT.RXEMPTY0
1:	ldr r0, [r7, #FSTAT]
	tst r0, r1
	bne 1b
	ldr r0, [r7, #RXF0]
	bx lr
	.include "rp2end.inc"
