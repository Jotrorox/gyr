; Two stores to 0x0100; regions.regions says that at PC [0x0000, 0x0006)
; 0x0100..0x0103 is a freed region, so the first store is reported and
; the second (at 0x000a) is not.
	ldi r16, 0x42
	sts 0x0100, r16		; 0x0002: in the region
	ldi r26, 0x00
	ldi r27, 0x01
	st X, r16		; 0x000a: after it
	break
