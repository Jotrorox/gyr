; A multiply: the ATtiny85 has none.
	ldi r16, 3
	ldi r17, 4
	.word 0x9f01		; mul r16, r17 (avr-as refuses it for the attiny85)
	break
