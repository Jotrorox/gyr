/* The stack switch of the blob OS layer (docs/blob_osi.md §4): RV32,
 * ilp32. esp_osi_switch(save, sp) stores the callee-saved registers and
 * the return address on the current stack, the stack pointer at *save,
 * then loads sp and returns into whatever stored it there: a thread that
 * blocked, the scheduler side, or a new thread's first frame. */
	.option norelax
	.text
	.globl esp_osi_switch
	.type esp_osi_switch, @function
	.p2align 1
esp_osi_switch:
	addi sp, sp, -64
	sw ra, 0(sp)
	sw s0, 4(sp)
	sw s1, 8(sp)
	sw s2, 12(sp)
	sw s3, 16(sp)
	sw s4, 20(sp)
	sw s5, 24(sp)
	sw s6, 28(sp)
	sw s7, 32(sp)
	sw s8, 36(sp)
	sw s9, 40(sp)
	sw s10, 44(sp)
	sw s11, 48(sp)
	sw sp, 0(a0)
	mv sp, a1
	lw ra, 0(sp)
	lw s0, 4(sp)
	lw s1, 8(sp)
	lw s2, 12(sp)
	lw s3, 16(sp)
	lw s4, 20(sp)
	lw s5, 24(sp)
	lw s6, 28(sp)
	lw s7, 32(sp)
	lw s8, 36(sp)
	lw s9, 40(sp)
	lw s10, 44(sp)
	lw s11, 48(sp)
	addi sp, sp, 64
	ret
	.size esp_osi_switch, . - esp_osi_switch
