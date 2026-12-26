@ The nRF52840 registers a trace names (docs/targets.md, "Nordic nRF52"):
@ a store to each register CLOCK, UART0, GPIOTE and the GPIO
@ models name (the
@ read-only HFCLKSTAT, IN and RXD loaded), one to CLOCK's POFCON, which
@ has no name and shows by address, and a load P0 refuses.
	.include "nrf.inc"
reset:
	movs r2, #1
	movs r3, #0
	ldr r0, =CLOCK
	str r3, [r0, #0x100]            @ EVENTS_HFCLKSTARTED
	str r3, [r0, #0x104]            @ EVENTS_LFCLKSTARTED
	str r3, [r0, #0x304]            @ INTENSET
	str r3, [r0, #0x308]            @ INTENCLR
	str r3, [r0, #0x400]            @ RESETREAS
	ldr r1, [r0, #0x40c]            @ HFCLKSTAT
	str r3, [r0, #0x51c]            @ GPREGRET
	str r3, [r0, #0x510]            @ POFCON: no name
	str r2, [r0, #0x8]              @ TASKS_LFCLKSTART
	str r2, [r0]                    @ TASKS_HFCLKSTART
	ldr r0, =UART0
	movs r1, #6
	str r1, [r0, #0x50c]            @ PSEL_TXD
	movs r1, #8
	str r1, [r0, #0x514]            @ PSEL_RXD
	ldr r1, =0x01d7e000
	str r1, [r0, #0x524]            @ BAUDRATE
	movs r1, #4
	str r1, [r0, #0x500]            @ ENABLE
	str r3, [r0, #0x304]            @ INTENSET
	str r3, [r0, #0x308]            @ INTENCLR
	str r3, [r0, #0x108]            @ EVENTS_RXDRDY
	str r3, [r0, #0x11c]            @ EVENTS_TXDRDY
	ldr r1, [r0, #0x518]            @ RXD
	str r2, [r0]                    @ TASKS_STARTRX
	str r2, [r0, #0x8]              @ TASKS_STARTTX
	movs r1, #'k'
	str r1, [r0, #0x51c]            @ TXD
	ldr r0, =P0
	str r3, [r0, #0x4]              @ OUT
	str r3, [r0, #0x8]              @ OUTSET
	str r3, [r0, #0xc]              @ OUTCLR
	ldr r1, [r0, #0x10]             @ IN
	str r3, [r0, #0x14]             @ DIR
	str r3, [r0, #0x18]             @ DIRSET
	str r3, [r0, #0x1c]             @ DIRCLR
	str r3, [r0, #0x20]             @ LATCH
	str r3, [r0, #0x24]             @ DETECTMODE
	movs r1, #3
	str r1, [r0, #0x218]            @ PIN_CNF6
	ldr r0, =GPIOTE
	str r3, [r0, #0x100]            @ EVENTS_IN0
	str r3, [r0, #0x17c]            @ EVENTS_PORT
	str r3, [r0, #0x304]            @ INTENSET
	str r3, [r0, #0x308]            @ INTENCLR
	str r3, [r0, #0x51c]            @ CONFIG3
	ldr r0, =P0
	ldr r1, [r0, #0x28]             @ no name: refused
	bkpt 0
	.include "nrfend.inc"
