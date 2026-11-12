@ The end of an RP2040 test program (rp2.inc): each exception it has no
@ handler for goes to `unused`, a bkpt.
	.ifdef nmi
	.set v_nmi, nmi + 1
	.else
	.set v_nmi, unused + 1
	.endif
	.ifdef hardfault
	.set v_hardfault, hardfault + 1
	.else
	.set v_hardfault, unused + 1
	.endif
	.ifdef svcall
	.set v_svcall, svcall + 1
	.else
	.set v_svcall, unused + 1
	.endif
	.ifdef pendsv
	.set v_pendsv, pendsv + 1
	.else
	.set v_pendsv, unused + 1
	.endif
	.ifdef systick
	.set v_systick, systick + 1
	.else
	.set v_systick, unused + 1
	.endif
	.ifdef irq0
	.set v_irq0, irq0 + 1
	.else
	.set v_irq0, unused + 1
	.endif
	.ifdef irq1
	.set v_irq1, irq1 + 1
	.else
	.set v_irq1, unused + 1
	.endif
	.ifdef irq2
	.set v_irq2, irq2 + 1
	.else
	.set v_irq2, unused + 1
	.endif
	.ifdef irq3
	.set v_irq3, irq3 + 1
	.else
	.set v_irq3, unused + 1
	.endif
	.ifdef irq4
	.set v_irq4, irq4 + 1
	.else
	.set v_irq4, unused + 1
	.endif
	.ifdef irq5
	.set v_irq5, irq5 + 1
	.else
	.set v_irq5, unused + 1
	.endif
	.ifdef irq6
	.set v_irq6, irq6 + 1
	.else
	.set v_irq6, unused + 1
	.endif
	.ifdef irq7
	.set v_irq7, irq7 + 1
	.else
	.set v_irq7, unused + 1
	.endif
	.ifdef irq8
	.set v_irq8, irq8 + 1
	.else
	.set v_irq8, unused + 1
	.endif
	.ifdef irq9
	.set v_irq9, irq9 + 1
	.else
	.set v_irq9, unused + 1
	.endif
	.ifdef irq10
	.set v_irq10, irq10 + 1
	.else
	.set v_irq10, unused + 1
	.endif
	.ifdef irq11
	.set v_irq11, irq11 + 1
	.else
	.set v_irq11, unused + 1
	.endif
	.ifdef irq12
	.set v_irq12, irq12 + 1
	.else
	.set v_irq12, unused + 1
	.endif
	.ifdef irq13
	.set v_irq13, irq13 + 1
	.else
	.set v_irq13, unused + 1
	.endif
	.ifdef irq14
	.set v_irq14, irq14 + 1
	.else
	.set v_irq14, unused + 1
	.endif
	.ifdef irq15
	.set v_irq15, irq15 + 1
	.else
	.set v_irq15, unused + 1
	.endif
	.ifdef irq16
	.set v_irq16, irq16 + 1
	.else
	.set v_irq16, unused + 1
	.endif
	.ifdef irq17
	.set v_irq17, irq17 + 1
	.else
	.set v_irq17, unused + 1
	.endif
	.ifdef irq18
	.set v_irq18, irq18 + 1
	.else
	.set v_irq18, unused + 1
	.endif
	.ifdef irq19
	.set v_irq19, irq19 + 1
	.else
	.set v_irq19, unused + 1
	.endif
	.ifdef irq20
	.set v_irq20, irq20 + 1
	.else
	.set v_irq20, unused + 1
	.endif
	.ifdef irq21
	.set v_irq21, irq21 + 1
	.else
	.set v_irq21, unused + 1
	.endif
	.ifdef irq22
	.set v_irq22, irq22 + 1
	.else
	.set v_irq22, unused + 1
	.endif
	.ifdef irq23
	.set v_irq23, irq23 + 1
	.else
	.set v_irq23, unused + 1
	.endif
	.ifdef irq24
	.set v_irq24, irq24 + 1
	.else
	.set v_irq24, unused + 1
	.endif
	.ifdef irq25
	.set v_irq25, irq25 + 1
	.else
	.set v_irq25, unused + 1
	.endif
unused:
	bkpt 1
	.ltorg
