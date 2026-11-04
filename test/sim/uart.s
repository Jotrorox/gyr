; A soft UART: "Hi\n" on PB1, 8N1 at 9600 baud from a 1 MHz clock (a bit
; is 104.17 cycles; each bit here takes 104).
.include "io.inc"
	stack_init
	ldi r16, 0x02
	out PORTB, r16		; idle high
	out DDRB, r16		; PB1 output
	ldi r30, lo8(msg)
	ldi r31, hi8(msg)
next:
	lpm r24, Z+
	tst r24
	breq done
	rcall putc
	rjmp next
done:
	break

putc:				; r24: the byte
	cbi PORTB, 1		; start bit
	rcall bitdelay
	ldi r25, 8
bit:
	sbrc r24, 0		; 5 cycles either way
	sbi PORTB, 1
	sbrs r24, 0
	cbi PORTB, 1
	lsr r24
	rcall bitdelay
	dec r25
	brne bit
	sbi PORTB, 1		; stop bit
	rcall bitdelay
	ret

bitdelay:			; 3 (rcall) + 88 + 4 (ret) cycles
	ldi r26, 29
1:	dec r26
	brne 1b
	nop
	ret

msg:
	.asciz "Hi\n"
