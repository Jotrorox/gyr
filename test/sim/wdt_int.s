; The watchdog in interrupt-and-reset mode, waking the part from
; power-down: the first timeout interrupts (and clears WDIE, toggling PB0),
; the second resets. The second boot stops.
.include "io.inc"
	rjmp reset		; 0
	.rept 11
	reti			; 1 .. 11
	.endr
	rjmp wdt		; 12 WDT
reset:
	in r16, MCUSR
	sbrc r16, 3
	rjmp second
	stack_init
	ldi r16, 0x01
	out DDRB, r16
	ldi r16, 0x48
	out WDTCR, r16		; WDIE | WDE, 16 ms
	ldi r16, 0x30
	out MCUCR, r16		; SE, power-down
	sei
loop:
	sleep
	rjmp loop
wdt:
	sbi PINB, 0
	reti
second:
	break
