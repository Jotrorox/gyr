; Timer0 overflow every 256 x 8 cycles; the interrupt toggles PB0 and the
; main loop sleeps in idle mode between interrupts.
.include "io.inc"
	rjmp reset		; 0
	reti			; 1 INT0
	reti			; 2 PCINT0
	reti			; 3 TIMER1_COMPA
	reti			; 4 TIMER1_OVF
	rjmp overflow		; 5 TIMER0_OVF
reset:
	stack_init
	ldi r16, 0x01
	out DDRB, r16
	ldi r16, 0x02
	out TIMSK, r16		; TOIE0
	ldi r16, 0x20
	out MCUCR, r16		; SE, idle
	sei
	ldi r16, 0x02
	out TCCR0B, r16		; clkIO / 8
loop:
	sleep
	rjmp loop
overflow:
	sbi PINB, 0		; toggle PB0
	reti
