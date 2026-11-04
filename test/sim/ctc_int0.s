; Timer0 in CTC mode (OCR0A = 99, clkIO / 1): a compare match every 100
; cycles toggles PB0. INT0 on falling edges of PB2 counts into 0x0060.
; The main loop sleeps in idle mode.
.include "io.inc"
	rjmp reset		; 0
	rjmp int0		; 1 INT0
	reti			; 2
	reti			; 3
	reti			; 4
	reti			; 5
	reti			; 6
	reti			; 7
	reti			; 8
	reti			; 9
	rjmp compa		; 10 TIMER0_COMPA
reset:
	stack_init
	ldi r16, 0x01
	out DDRB, r16
	ldi r16, 0x04
	out PORTB, r16		; pull-up on PB2
	ldi r16, 99
	out OCR0A, r16
	ldi r16, 0x02
	out TCCR0A, r16		; CTC
	ldi r16, 0x10
	out TIMSK, r16		; OCIE0A
	ldi r16, 0x22
	out MCUCR, r16		; SE, idle; ISC0 = 2: falling edge
	ldi r16, 0x40
	out GIMSK, r16		; INT0
	sei
	ldi r16, 0x01
	out TCCR0B, r16		; clkIO / 1
loop:
	sleep
	rjmp loop
compa:
	sbi PINB, 0
	reti
int0:
	push r24
	lds r24, 0x0060
	inc r24
	sts 0x0060, r24
	pop r24
	reti
