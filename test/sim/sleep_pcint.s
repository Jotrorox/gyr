; Power-down sleep until a pin change on PB2 (a pulled-up button); then PB0
; goes high and the program stops. The cycle counts are in sleep_pcint.sim.
.include "io.inc"
	rjmp reset		; vector 0
	reti			; 1 INT0
	rjmp pcint		; 2 PCINT0
reset:
	stack_init		; 4 cycles
	ldi r16, 0x01
	out DDRB, r16		; PB0 output
	ldi r16, 0x04
	out PORTB, r16		; pull-up on PB2
	out PCMSK, r16		; PCINT2
	ldi r16, 0x20
	out GIMSK, r16		; PCIE
	ldi r16, 0x30
	out MCUCR, r16		; SE, SM = 2: power-down
	sei
	sleep
	sbi PORTB, 0
	break
pcint:
	reti
