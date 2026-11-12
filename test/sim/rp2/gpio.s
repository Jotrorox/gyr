@ GPIO25 (the Pico's LED) driven by the SIO (docs/sim_rp2.md §5, §6): the
@ IO bank and the pads out of reset, GPIO25's function the SIO (5), its
@ output enabled through GPIO_OE_SET, then set, cleared and flipped
@ through GPIO_OUT_SET, _CLR and _XOR, the core still on the ring
@ oscillator. gpio.sim derives the times.
	.include "rp2.inc"
reset:
	ldr r0, =RESETS_RESET_CLR
	ldr r1, =(1 << 5) | (1 << 8)    @ io_bank0, pads_bank0
	str r1, [r0]                    @ out of reset
	ldr r0, =RESETS_RESET_DONE
1:	ldr r2, [r0]
	ands r2, r1
	cmp r2, r1
	bne 1b
	ldr r0, =IO_BANK0 + 8 * 25 + 4  @ GPIO25_CTRL
	movs r1, #5                     @ funcsel: the SIO
	str r1, [r0]
	ldr r0, =SIO
	ldr r1, =1 << 25
	str r1, [r0, #0x24]             @ GPIO_OE_SET
	str r1, [r0, #0x14]             @ GPIO_OUT_SET: high
	movs r2, #10
2:	subs r2, #1
	bne 2b
	str r1, [r0, #0x18]             @ GPIO_OUT_CLR: low
	str r1, [r0, #0x1c]             @ GPIO_OUT_XOR: high
	str r1, [r0, #0x1c]             @ GPIO_OUT_XOR: low
	ldr r2, [r0, #0x10]             @ GPIO_OUT reads it back
	ldr r3, [r0, #0x04]             @ GPIO_IN: the pin's level
	bkpt 0
	.include "rp2end.inc"
