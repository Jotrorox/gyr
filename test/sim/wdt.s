; The trap pattern of task 18: write a reason code to the two reserved
; bytes at the top of SRAM, let the watchdog reset the part, and read
; them back at the next boot, with MCUSR.WDRF telling why it booted.
.include "io.inc"
	in r16, MCUSR
	sbrc r16, 3		; WDRF: the second boot
	rjmp second
	ldi r16, 0xab
	sts 0x025e, r16
	ldi r16, 0xcd
	sts 0x025f, r16
	ldi r16, 0x08
	out WDTCR, r16		; WDE, 16 ms
hang:
	rjmp hang
second:
	sts 0x0060, r16		; MCUSR as the second boot found it
	ldi r17, 0
	out MCUSR, r17		; clear WDRF, so that WDE can be cleared
	ldi r17, 0x18
	out WDTCR, r17		; WDCE | WDE: the timed sequence
	ldi r17, 0
	out WDTCR, r17		; watchdog off
	lds r18, 0x025e
	sts 0x0061, r18		; the reason code survived
	break
