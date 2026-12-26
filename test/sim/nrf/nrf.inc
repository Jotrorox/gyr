@ The nRF52840 test programs' common part (docs/targets.md, "Nordic
@ nRF52"): a vector table at 0x27000 (CORTEX.vectors) with the stack at
@ the top of SRAM, every exception but reset at `unused`, a bkpt, and the
@ blocks' addresses, from regs.gyr.
	.syntax unified
	.cpu cortex-m4
	.thumb
	.text
	.global vectors
vectors:
	.word 0x20040000
	.word reset + 1
	.rept 14
	.word unused + 1
	.endr
	.rept 16
	.word unused + 1
	.endr

	.equ CLOCK, 0x40000000      @ CLOCK and POWER share the block
	.equ UART0, 0x40002000
	.equ GPIOTE, 0x40006000
	.equ TIMER1, 0x40009000
	.equ NVMC, 0x4001e000
	.equ P0, 0x50000500         @ OUT +4 ... DETECTMODE +0x24, PIN_CNF +0x200
	.equ P1, 0x50000800

	@ wait until the word at [r0, #off] is not 0, then clear it
	.macro event off
1:	ldr r1, [r0, #\off]
	cmp r1, #0
	beq 1b
	movs r1, #0
	str r1, [r0, #\off]
	.endm
