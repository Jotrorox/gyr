@ A register of the private peripheral bus the simulator does not model
@ (docs/sim_cm.md §5): SHCSR, which only a debugger reaches on ARMv6-M.
	.syntax unified
	.cpu cortex-m0plus
	.thumb
	.text
	.word 0x20008000, reset + 1
	.space 46 * 4
reset:
	ldr r0, =0xe000ed24
	ldr r1, [r0]
	bkpt 0
	.ltorg
