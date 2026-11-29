; ATtiny85 I/O addresses (in/out/sbi/cbi numbering: data address - 0x20),
; from std/hal/devices/attiny85/attiny85.gyr.
.equ PCMSK, 0x15
.equ PINB, 0x16
.equ DDRB, 0x17
.equ PORTB, 0x18
.equ WDTCR, 0x21
.equ OCR0B, 0x28
.equ OCR0A, 0x29
.equ TCCR0A, 0x2a
.equ GTCCR, 0x2c
.equ TCNT0, 0x32
.equ TCCR0B, 0x33
.equ MCUSR, 0x34
.equ MCUCR, 0x35
.equ TIFR, 0x38
.equ TIMSK, 0x39
.equ GIFR, 0x3a
.equ GIMSK, 0x3b
.equ SPL, 0x3d
.equ SPH, 0x3e
.equ SREG, 0x3f

; SP = 0x025d: RAMEND minus the two reserved bytes
.macro stack_init
	ldi r16, 0x02
	out SPH, r16
	ldi r16, 0x5d
	out SPL, r16
.endm
