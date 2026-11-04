; Warnings the simulator gives: a register the manifest names but the
; simulator does not model (USICR), and PB3 driven by the script while it
; is an output. Then a refused Timer0 setting: the output compare pins.
.include "io.inc"
.equ USICR, 0x0d
	ldi r16, 0x08
	out DDRB, r16		; PB3 output, low
	ldi r16, 0x10
	out USICR, r16		; warning: not modelled
	out USICR, r16		; once
	ldi r16, 100
wait:
	dec r16
	brne wait
	ldi r16, 0x40
	out TCCR0A, r16		; COM0A = 1: refused
	break
