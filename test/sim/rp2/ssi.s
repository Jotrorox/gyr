@ XIP_SSI and the flash behind it (docs/sim_rp2.md §9), one case per run:
@ the word at 0x20002000 (a script's `at 0us: mem`) picks it. The code
@ that changes the SSI runs from SRAM (.ram), as code must while XIP is
@ off; it reads the flash's JEDEC ID first in every case.
@ 0: the ID, then the boot ROM's serial 0x03 XIP set up again, and a jump
@    back to a flash line not fetched before (a miss the SSI serves);
@ 1: the SSI left disabled, then that jump (the miss cannot be served);
@ 2: CTRLR0 written while the SSI is enabled;
@ 3: XIP as quad I/O without a command, the flash not in continuous-read
@    mode, then the jump.
	.include "rp2.inc"
	.equ SSI, 0x18000000                  @ CTRLR0 +0, SSIENR +8, SR +0x28, DR0 +0x60, SPI_CTRLR0 +0xf4
reset:
	ldr r0, =ram_code + 1
	bx r0
	.align 6
far:	ldr r0, =0x20002004                   @ a line of its own: the miss after the set-up
	str r4, [r0]
	bkpt 0
	.section .ram, "ax"
	.align 2
ram_code:
	ldr r3, =SSI
	movs r1, #0
	str r1, [r3, #8]                      @ SSIENR: off
	ldr r1, =7 << 16
	str r1, [r3, #0]                      @ CTRLR0: 8-bit frames, transmit and receive
	movs r1, #1
	str r1, [r3, #8]
	movs r1, #0x9f                        @ JEDEC ID and three bytes to clock it out
	str r1, [r3, #0x60]
	str r1, [r3, #0x60]
	str r1, [r3, #0x60]
	str r1, [r3, #0x60]
1:	ldr r1, [r3, #0x28]                   @ SR: until TFE and not BUSY
	movs r0, #5
	ands r1, r0
	cmp r1, #4
	bne 1b
	ldr r4, [r3, #0x60]
	ldr r4, [r3, #0x60]                   @ 0xef: Winbond
	ldr r5, [r3, #0x60]                   @ 0x40
	ldr r6, [r3, #0x60]                   @ 0x15: 16 Mbit
	ldr r0, =0x20002000
	ldr r0, [r0]
	cmp r0, #1
	beq c1
	cmp r0, #2
	beq c2
	cmp r0, #3
	beq c3
	movs r1, #0                           @ case 0
	str r1, [r3, #8]
	ldr r1, =0x001f0300                   @ 32-bit frames, EEPROM read; SPI_CTRLR0 is still 0x03's
	str r1, [r3, #0]
	movs r1, #1
	str r1, [r3, #8]
	b back
c1:	movs r1, #0
	str r1, [r3, #8]
	b back
c2:	ldr r1, =0x001f0300
	str r1, [r3, #0]
	b back
c3:	movs r1, #0
	str r1, [r3, #8]
	ldr r1, =2 << 21 | 31 << 16 | 3 << 8
	str r1, [r3, #0]
	ldr r1, =0xa0002022
	ldr r2, =SSI + 0xf4
	str r1, [r2]
	movs r1, #1
	str r1, [r3, #8]
back:	ldr r0, =far + 1
	bx r0
	.ltorg
	.text
	.include "rp2end.inc"
