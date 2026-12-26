@ What the nRF52840's models refuse (docs/targets.md, "Nordic nRF52"), one
@ case per run: the word at 0x20000100 (a script's `at 0us: mem`) picks it.
@  0: a PIN_CNF with SENSE 1        8: TIMER1_TASKS_COUNT
@  1: P1's PIN_CNF20 (16 pins)      9: UART0_ENABLE 8, the UARTE
@  2: GPIOTE in task mode          10: UART0_TXD before STARTTX
@  3: LFCLKSTART from the crystal  11: UART0_TXD a third time in a byte
@  4: CLOCK's calibration task     12: UART0_SHORTS
@  5: POWER_SYSTEMOFF              13: UART0_BAUDRATE below 1200 baud
@  6: NVMC_ERASEPAGE without EEN   14: UART0_CONFIG with parity
@  7: TIMER1 started in counter    15: a load from CLOCK that no model
@     mode                             implements (0x600)
@ 16, 17: GPIOTE, two channels on a pin and a task
	.include "nrf.inc"
reset:
	ldr r0, =0x20000100
	ldr r0, [r0]
	adr r1, cases
	ldr r0, [r1, r0, lsl #2]
	movs r2, #1
	bx r0
	.align 2
cases:	.word c0 + 1, c1 + 1, c2 + 1, c3 + 1, c4 + 1, c5 + 1, c6 + 1, c7 + 1
	.word c8 + 1, c9 + 1, c10 + 1, c11 + 1, c12 + 1, c13 + 1, c14 + 1, c15 + 1
	.word c16 + 1, c17 + 1
c0:	ldr r0, =P0
	ldr r1, =0x10000
	str r1, [r0, #0x200]            @ PIN_CNF0: SENSE 1, reserved
	bkpt 0
c1:	ldr r0, =P1
	str r2, [r0, #0x250]            @ PIN_CNF20
	bkpt 0
c2:	ldr r0, =GPIOTE
	movs r1, #3
	str r1, [r0, #0x510]            @ CONFIG0: MODE task
	bkpt 0
c3:	ldr r0, =CLOCK
	str r2, [r0, #0x518]            @ LFCLKSRC: Xtal
	str r2, [r0, #0x8]              @ TASKS_LFCLKSTART
	bkpt 0
c4:	ldr r0, =CLOCK
	str r2, [r0, #0x10]             @ TASKS_CAL
	bkpt 0
c5:	ldr r0, =CLOCK
	str r2, [r0, #0x500]            @ SYSTEMOFF
	bkpt 0
c6:	ldr r0, =NVMC
	ldr r1, =0xf3000
	str r1, [r0, #0x508]            @ ERASEPAGE, CONFIG REN
	bkpt 0
c7:	ldr r0, =TIMER1
	str r2, [r0, #0x504]            @ MODE: counter
	str r2, [r0]                    @ TASKS_START
	bkpt 0
c8:	ldr r0, =TIMER1
	str r2, [r0, #0x8]              @ TASKS_COUNT
	bkpt 0
c9:	ldr r0, =UART0
	movs r1, #8
	str r1, [r0, #0x500]            @ ENABLE: UARTE
	bkpt 0
c10:	ldr r0, =UART0
	movs r1, #4
	str r1, [r0, #0x500]
	str r1, [r0, #0x51c]            @ TXD, not started
	bkpt 0
c11:	ldr r0, =UART0
	movs r1, #4
	str r1, [r0, #0x500]
	str r2, [r0, #0x8]              @ STARTTX
	str r1, [r0, #0x51c]            @ sent
	str r1, [r0, #0x51c]            @ pending
	str r1, [r0, #0x51c]            @ refused
	bkpt 0
c12:	ldr r0, =UART0
	str r2, [r0, #0x200]            @ SHORTS: ENDRX_STARTRX
	bkpt 0
c13:	ldr r0, =UART0
	ldr r1, =0x0004f000
	str r1, [r0, #0x524]            @ BAUDRATE: 1200 baud, the slowest
	ldr r1, =0x0004e000
	str r1, [r0, #0x524]            @ below it

	bkpt 0
c14:	ldr r0, =UART0
	movs r1, #0xe
	str r1, [r0, #0x56c]            @ CONFIG: even parity
	bkpt 0
c15:	ldr r0, =CLOCK
	ldr r1, [r0, #0x600]
	bkpt 0
c16:	ldr r0, =GPIOTE
	ldr r1, =0x10501
	str r1, [r0, #0x510]            @ CONFIG0: P0.05
	str r1, [r0, #0x514]            @ CONFIG1: the same pin
	bkpt 0
c17:	ldr r0, =GPIOTE
	str r2, [r0]                    @ TASKS_OUT0
	bkpt 0
	.include "nrfend.inc"
