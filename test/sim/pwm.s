; Timer0 in phase correct PWM (mode 1, clkIO / 1, top 0xff): TOV0 at
; bottom, every 510 cycles; then fast PWM with top OCR0A = 49 (mode 7):
; TOV0 every 50 cycles. The overflow interrupt toggles PB0 and counts; after
; four phase correct periods the program switches mode.
.include "io.inc"
	rjmp reset
	.rept 4
	reti
	.endr
	rjmp overflow		; 5
reset:
	stack_init
	ldi r16, 0x01
	out DDRB, r16
	ldi r16, 0x02
	out TIMSK, r16
	ldi r16, 0x01
	out TCCR0A, r16		; WGM = 1: phase correct
	ldi r16, 0x01
	out TCCR0B, r16		; clkIO / 1
	clr r20
	sei
wait:
	cpi r20, 4
	brne wait
	ldi r16, 49
	out OCR0A, r16		; buffered: takes effect at top
	ldi r16, 0x03
	out TCCR0A, r16
	ldi r16, 0x09
	out TCCR0B, r16		; WGM = 7: fast PWM, top OCR0A
spin:
	rjmp spin
overflow:
	sbi PINB, 0
	inc r20
	reti
