; Warnings the simulator gives: a register the manifest names but the
; simulator does not model (ADCSRA; the USI is modelled since task
; 22), and PB3 driven by the script while it is an output. Then a
; refused Timer0 setting: the output compare pins.
.include "io.inc"
.equ ADCSRA, 0x06
	ldi r16, 0x08
	out DDRB, r16		; PB3 output, low
	ldi r16, 0x10
	out ADCSRA, r16		; warning: not modelled
	out ADCSRA, r16		; once
	ldi r16, 100
wait:
	dec r16
	brne wait
	ldi r16, 0x40
	out TCCR0A, r16		; COM0A = 1: refused
	break
