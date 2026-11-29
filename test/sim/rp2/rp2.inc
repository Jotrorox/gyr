@ The RP2040 test programs' common part (docs/sim_rp2.md §9): the vector
@ table at 0x10000100 (CORTEX.vectors) with core 0's stack at the top of
@ SRAM and exceptions 1..47, and the addresses of the registers they use,
@ from regs.gyr. A program defines the handlers it uses (reset, irq5, ...)
@ and includes rp2end.inc at its end, which points the others at a bkpt.
	.syntax unified
	.cpu cortex-m0plus
	.thumb
	.text
	.global vectors
vectors:
	.word 0x20042000
	.word reset + 1, v_nmi, v_hardfault
	.word 0, 0, 0, 0, 0, 0, 0
	.word v_svcall, 0, 0, v_pendsv, v_systick
	.word v_irq0, v_irq1, v_irq2, v_irq3, v_irq4, v_irq5, v_irq6, v_irq7
	.word v_irq8, v_irq9, v_irq10, v_irq11, v_irq12, v_irq13, v_irq14, v_irq15
	.word v_irq16, v_irq17, v_irq18, v_irq19, v_irq20, v_irq21, v_irq22, v_irq23
	.word v_irq24, v_irq25, 0, 0, 0, 0, 0, 0
	@ the code starts at 0x100001c0

	.equ RESETS_RESET, 0x4000c000
	.equ RESETS_RESET_CLR, 0x4000f000      @ the clear alias, +0x3000
	.equ RESETS_RESET_DONE, 0x4000c008
	.equ CLOCKS, 0x40008000                @ CLK_REF_CTRL +0x30, CLK_SYS_CTRL +0x3c, ..._SELECTED +0x38, +0x44
	.equ XOSC, 0x40024000                  @ CTRL +0, STATUS +4, STARTUP +0xc
	.equ PLL_SYS, 0x40028000               @ CS +0, PWR +4, FBDIV_INT +8, PRIM +0xc
	.equ WATCHDOG_TICK, 0x4005802c
	.equ IO_BANK0, 0x40014000              @ GPIOn_CTRL at +8n+4
	.equ PADS_BANK0, 0x4001c000            @ GPIOn at +4n+4
	.equ TIMER, 0x40054000
	.equ UART0, 0x40034000
	.equ SIO, 0xd0000000
	.equ NVIC_ISER, 0xe000e100
