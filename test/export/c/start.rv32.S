/* The startup of test/export/c/blink.c on an RV32 test part (docs/export.md
 * §7, §8): the core starts at its first byte (RISCV.boot); sp at the stack
 * top, .data copied from flash, .bss cleared, main called; ebreak after it,
 * where the simulator stops. The linker gives __stack_top, __data_load,
 * __data_start, __data_end, __bss_start and __bss_end. Only a0-a5: it
 * serves RV32E too. */
	.option norelax
	.section .text.start, "ax"
	.global reset
	.type reset, @function
reset:
	la sp, __stack_top
	la a0, __data_load
	la a1, __data_start
	la a2, __data_end
1:	bgeu a1, a2, 2f
	lw a3, 0(a0)
	sw a3, 0(a1)
	addi a0, a0, 4
	addi a1, a1, 4
	j 1b
2:	la a1, __bss_start
	la a2, __bss_end
3:	bgeu a1, a2, 4f
	sw zero, 0(a1)
	addi a1, a1, 4
	j 3b
4:	call main
5:	ebreak
	j 5b
