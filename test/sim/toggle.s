; PB0 follows PB2, polled. The loop takes 6 cycles while PB2 is low and 7
; while it is high, and in PINB reads the level of the cycle before, so a
; scripted edge at cycle T shows on PB0 at a cycle worked out in toggle.sim.
.include "io.inc"
	ldi r16, 0x01		; 0: 1 cycle
	out DDRB, r16		; 1: PB0 is an output
loop:
	sbic PINB, 2		; 2: 1, or 2 skipping the rjmp
	rjmp high		; 2
	cbi PORTB, 0		; 2
	rjmp loop		; 2
high:
	sbi PORTB, 0		; 2
	rjmp loop		; 2
