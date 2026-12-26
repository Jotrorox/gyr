@ Every register the nRF52840's models implement, read and written once
@ (docs/targets.md, "Nordic nRF52"); what the program reads goes to the
@ log at 0x20000200, a word each, for the case to compare.
@ CLOCK: HFXO and LFRC started, stopped and the start repeated on a
@ running crystal. POWER's registers read back. GPIO: OUT, OUTSET,
@ OUTCLR, DIR and its set and clear, IN with a pull, LATCH, PIN_CNF as a
@ byte and a halfword, P1's 16 pins; SENSE, LATCH and DETECT in both
@ modes, and GPIOTE's PORT and channel events, from P0.09's pull turned
@ over. NVMC: a page erased and a word
@ written at 0xf3000. TIMER1 at 1 MHz: CC0 with the CLEAR short, a
@ capture, STOP and CLEAR, CC1 with the STOP short, SHUTDOWN. UART0 at
@ 115200 baud: "AB" sent back to back on P0.06, then the script's seven
@ bytes on P0.08 overrun the FIFO and a held low line is a framing error.
	.include "nrf.inc"
	.equ log, 0x20000200
	.macro rd base, off
	ldr r1, [\base, #\off]
	str r1, [r7], #4
	.endm
reset:
	ldr r7, =log
	@ ---- CLOCK and POWER
	ldr r0, =CLOCK
	movs r2, #1
	str r2, [r0]                    @ TASKS_HFCLKSTART
	event 0x100
	str r2, [r0]                    @ again: started at once
	event 0x100
	rd r0, 0x40c                    @ HFCLKSTAT 0x10001
	rd r0, 0x408                    @ HFCLKRUN
	str r2, [r0, #0x4]              @ TASKS_HFCLKSTOP
	rd r0, 0x40c                    @ 0
	movs r3, #0
	str r3, [r0, #0x518]            @ LFCLKSRC: RC
	str r2, [r0, #0x8]              @ TASKS_LFCLKSTART
	event 0x104
	rd r0, 0x418                    @ LFCLKSTAT 0x10000
	rd r0, 0x414
	rd r0, 0x41c
	str r2, [r0, #0xc]              @ TASKS_LFCLKSTOP
	rd r0, 0x418
	str r2, [r0, #0x78]             @ TASKS_CONSTLAT
	str r2, [r0, #0x7c]             @ TASKS_LOWPWR
	rd r0, 0x400                    @ RESETREAS
	str r3, [r0, #0x400]
	movs r1, #0x22
	str r1, [r0, #0x510]            @ POFCON
	movs r1, #0x5a
	str r1, [r0, #0x520]            @ GPREGRET2
	movs r1, #0x20
	str r1, [r0, #0x528]            @ HFXODEBOUNCE
	str r2, [r0, #0x578]            @ DCDCEN
	str r2, [r0, #0x5b4]            @ LFRCMODE
	movs r1, #0x31
	str r1, [r0, #0x51c]            @ GPREGRET, in the report
	rd r0, 0x428
	rd r0, 0x438
	rd r0, 0x510
	rd r0, 0x518
	rd r0, 0x51c
	rd r0, 0x520
	rd r0, 0x528
	rd r0, 0x578
	rd r0, 0x5b4
	rd r0, 0x640
	ldrb r1, [r0, #0x51d]           @ a byte lane of GPREGRET: 0
	str r1, [r7], #4
	@ ---- GPIO
	ldr r0, =P0
	movs r1, #0x0f
	str r1, [r0, #0x14]             @ DIR: pins 0..3 out
	movs r1, #0x70
	str r1, [r0, #0x18]             @ DIRSET: 4, 5, 6 (UART0's TXD)
	movs r1, #0x03
	str r1, [r0, #0x1c]             @ DIRCLR: 0, 1
	rd r0, 0x14                     @ 0x7c
	rd r0, 0x18
	rd r0, 0x1c
	movs r1, #0x44
	str r1, [r0, #0x4]              @ OUT
	movs r1, #0x08
	str r1, [r0, #0x8]              @ OUTSET
	movs r1, #0x04
	str r1, [r0, #0xc]              @ OUTCLR
	rd r0, 0x4                      @ 0x48: TXD's pin idles high
	rd r0, 0x8
	rd r0, 0xc
	movs r1, #0x0c
	str r1, [r0, #0x21c]            @ PIN_CNF7: input, pull-up
	str r1, [r0, #0x220]            @ PIN_CNF8, UART0's RXD: the same
	rd r0, 0x10                     @ IN 0x180: 7, 8 pulled up; 3, 6 unbuffered
	str r1, [r0, #0x10]             @ IN: read-only
	rd r0, 0x20                     @ LATCH
	str r1, [r0, #0x20]
	rd r0, 0x24                     @ DETECTMODE
	str r3, [r0, #0x24]
	ldrb r1, [r0, #0x21c]           @ PIN_CNF7, a byte
	str r1, [r7], #4
	ldrh r1, [r0, #0x21c]           @ and a halfword
	str r1, [r7], #4
	ldr r0, =P1
	ldr r1, =0x1ffff
	str r1, [r0, #0x4]              @ OUT: 16 pins
	rd r0, 0x4                      @ 0xffff
	@ ---- SENSE and GPIOTE, on P0.09
	ldr r0, =P0
	ldr r6, =GPIOTE
	ldr r4, =0x3000c                @ pulled up, low sensed
	ldr r5, =0x30004                @ pulled down, low sensed
	str r4, [r0, #0x224]
	ldr r1, =0x30901
	str r1, [r6, #0x510]            @ CONFIG0: P0.09, either edge
	movs r1, #1
	str r1, [r6, #0x304]            @ INTENSET, the NVIC's line off
	str r5, [r0, #0x224]            @ low: DETECT, LATCH, IN0
	rd r6, 0x17c                    @ EVENTS_PORT 1
	rd r6, 0x100                    @ EVENTS_IN0 1
	str r3, [r6, #0x17c]
	str r3, [r6, #0x100]
	rd r0, 0x20                     @ LATCH 0x200
	movw r1, #0x200
	str r1, [r0, #0x20]             @ still low: stays, and no edge of DETECT
	rd r0, 0x20                     @ 0x200
	rd r6, 0x17c                    @ 0
	str r2, [r0, #0x24]             @ DETECTMODE: LDETECT
	rd r0, 0x24                     @ 1
	movw r1, #0x200
	str r1, [r0, #0x20]             @ still low: PORT again
	rd r6, 0x17c                    @ 1
	str r3, [r6, #0x17c]
	str r4, [r0, #0x224]            @ high: LATCH stays, IN0 again
	rd r0, 0x20                     @ 0x200
	rd r6, 0x100                    @ 1
	movw r1, #0x200
	str r1, [r0, #0x20]
	rd r0, 0x20                     @ 0
	rd r6, 0x17c                    @ 0
	str r3, [r6, #0x100]
	rd r6, 0x510                    @ CONFIG0
	rd r6, 0x304
	str r2, [r6, #0x308]            @ INTENCLR
	str r3, [r6, #0x510]
	str r3, [r0, #0x24]
	str r3, [r0, #0x224]
	@ ---- NVMC
	ldr r0, =NVMC
	rd r0, 0x400
	rd r0, 0x408
	rd r0, 0x548
	rd r0, 0x54c
	movs r1, #2
	str r1, [r0, #0x504]            @ CONFIG: EEN
	ldr r4, =0xf3000
	str r4, [r0, #0x508]            @ ERASEPAGE
	rd r0, 0x504
	str r2, [r0, #0x504]            @ CONFIG: WEN
	ldr r1, =0x4e524632
	str r1, [r4]
	str r3, [r0, #0x504]
	ldr r1, =0x101
	str r1, [r0, #0x540]            @ ICACHECNF
	rd r0, 0x540
	@ ---- TIMER1
	ldr r0, =TIMER1
	movs r1, #4
	str r1, [r0, #0x510]            @ PRESCALER: 1 MHz
	movs r1, #3
	str r1, [r0, #0x508]            @ BITMODE: 32
	str r3, [r0, #0x504]            @ MODE: timer
	rd r0, 0x510
	rd r0, 0x508
	rd r0, 0x504
	rd r0, 0x0                      @ a task: 0
	movs r1, #50
	str r1, [r0, #0x540]            @ CC0
	str r2, [r0, #0x200]            @ SHORTS: COMPARE0_CLEAR
	rd r0, 0x200
	str r2, [r0]                    @ START
	event 0x140
	str r2, [r0, #0x48]             @ CAPTURE2: below 50, cleared
	rd r0, 0x548
	str r2, [r0, #0x4]              @ STOP
	str r2, [r0, #0xc]              @ CLEAR
	movs r1, #20
	str r1, [r0, #0x544]            @ CC1
	ldr r1, =0x200
	str r1, [r0, #0x200]            @ SHORTS: COMPARE1_STOP
	str r2, [r0]
	event 0x144
	str r2, [r0, #0x4c]             @ CAPTURE3: 20, stopped
	rd r0, 0x54c
	ldrb r1, [r0, #0x544]           @ CC1, a byte
	str r1, [r7], #4
	str r2, [r0, #0x10]             @ SHUTDOWN
	@ ---- UART0
	ldr r0, =UART0
	str r3, [r0, #0x56c]            @ CONFIG: 8N1
	ldr r1, =0x01d7e000
	str r1, [r0, #0x524]            @ BAUDRATE: 115200
	mvn r1, #0
	str r1, [r0, #0x508]            @ PSEL.RTS, CTS: disconnected
	str r1, [r0, #0x510]
	movs r1, #6
	str r1, [r0, #0x50c]            @ PSEL.TXD: P0.06
	movs r1, #8
	str r1, [r0, #0x514]            @ PSEL.RXD: P0.08
	movs r1, #4
	str r1, [r0, #0x500]            @ ENABLE: UART
	rd r0, 0x500
	rd r0, 0x50c
	rd r0, 0x514
	rd r0, 0x524
	rd r0, 0x56c
	rd r0, 0x200
	rd r0, 0x518                    @ RXD, empty: 0
	rd r0, 0x0
	str r2, [r0, #0x8]              @ STARTTX
	movs r1, #'A'
	str r1, [r0, #0x51c]
	movs r1, #'B'
	str r1, [r0, #0x51c]            @ pending behind A
	event 0x11c
	event 0x11c
	str r2, [r0, #0xc]              @ STOPTX
	str r2, [r0]                    @ STARTRX
	event 0x124                     @ ERROR: the seventh byte, OVERRUN
	rd r0, 0x480                    @ 1
	str r1, [r0, #0x480]            @ cleared
	rd r0, 0x518                    @ '0', and RXDRDY again for '1'
	rd r0, 0x518
	rd r0, 0x108
	event 0x124                     @ FRAMING
	rd r0, 0x480                    @ 4
	str r2, [r0, #0x4]              @ STOPRX: RXTO
	rd r0, 0x144
	str r2, [r0, #0x1c]             @ SUSPEND
	bkpt 0
	.include "nrfend.inc"
