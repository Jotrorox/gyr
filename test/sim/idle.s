; Sleeps in power-down with interrupts off: nothing can wake it.
.include "io.inc"
	ldi r16, 0x30
	out MCUCR, r16
	sleep
	break
