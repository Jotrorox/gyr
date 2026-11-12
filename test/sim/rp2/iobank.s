@ The IO bank and the pads (docs/sim_rp2.md §5): GPIO2's rising edges
@ interrupt core 0 (PROC0_INTE0, IO_IRQ_BANK0) and the handler flips
@ GPIO25; the SIO drives GPIO3, GPIO4 and GPIO25 high, but GPIO3's function
@ is still none (31) and GPIO4's pad has its output disabled (OD), so only
@ GPIO25 is driven; GPIO5 is pulled up by its pad, and GPIO_IN reads it.
	.include "rp2.inc"
reset:
	ldr r0, =RESETS_RESET_CLR
	ldr r1, =(1 << 5) | (1 << 8)
	str r1, [r0]
	ldr r0, =IO_BANK0
	movs r1, #5
	str r1, [r0, #8 * 2 + 4]        @ GPIO2: SIO (an input)
	str r1, [r0, #8 * 4 + 4]        @ GPIO4: SIO
	str r1, [r0, #8 * 5 + 4]        @ GPIO5: SIO
	ldr r2, =IO_BANK0 + 8 * 25 + 4
	str r1, [r2]                    @ GPIO25: SIO
	ldr r2, =PADS_BANK0
	movs r1, #0xd6                  @ OD, IE, drive, schmitt, pull-down
	str r1, [r2, #4 + 4 * 4]        @ GPIO4
	movs r1, #0x5a                  @ IE, pull-up
	str r1, [r2, #4 + 4 * 5]        @ GPIO5
	ldr r7, =SIO
	ldr r6, =(1 << 25) | (1 << 3) | (1 << 4)
	str r6, [r7, #0x24]             @ GPIO_OE_SET
	str r6, [r7, #0x14]             @ GPIO_OUT_SET
	ldr r1, [r7, #0x04]             @ GPIO_IN
	ldr r4, =0x20000000
	str r1, [r4]
	ldr r6, =1 << 25
	movs r1, #8
	lsls r1, #8                     @ bit 11: GPIO2's edge_high
	ldr r3, =IO_BANK0 + 0x100
	str r1, [r3]                    @ PROC0_INTE0
	ldr r2, =NVIC_ISER
	ldr r1, =1 << 13
	str r1, [r2]                    @ IO_IRQ_BANK0
1:	wfi
	b 1b

irq13:
	movs r1, #8
	lsls r1, #8
	ldr r3, =IO_BANK0 + 0xf0
	str r1, [r3]                    @ INTR0: clear the edge (w1c)
	str r6, [r7, #0x1c]             @ GPIO_OUT_XOR
	bx lr
	.include "rp2end.inc"
