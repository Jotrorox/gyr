# The every-relocation fixture for RV32, first object (docs/link.md §9):
# one place per relocation type the linker applies, each naming a symbol
# of rel_b.rv32.S, of this object or of the Mote image (mote_cb, which
# build.sh's reference link gets from --defsym). Assembled with
# relaxation on, so that every instruction's relocation has its
# R_RISCV_RELAX beside it, local branches are relocated too, differences
# of labels are ADD/SUB pairs, and the .p2align is an R_RISCV_ALIGN.

	.text
	.globl	rel_entry
	.type	rel_entry, @function
rel_entry:
	lui	a0, %hi(ext_data)		# R_RISCV_HI20
	addi	a0, a0, %lo(ext_data)		# R_RISCV_LO12_I
	lw	a1, %lo(ext_data + 4)(a0)	# R_RISCV_LO12_I, an addend
	sw	a1, %lo(ext_data + 8)(a0)	# R_RISCV_LO12_S
.Lpc0:
	auipc	a2, %pcrel_hi(ext_data)		# R_RISCV_PCREL_HI20
	addi	a2, a2, %pcrel_lo(.Lpc0)	# R_RISCV_PCREL_LO12_I
.Lpc1:
	auipc	a3, %pcrel_hi(ext_data + 0x7fc)	# R_RISCV_PCREL_HI20, an addend that carries
	sw	a1, %pcrel_lo(.Lpc1)(a3)	# R_RISCV_PCREL_LO12_S
	call	ext_func			# R_RISCV_CALL_PLT
	.reloc	., R_RISCV_CALL, ext_func	# R_RISCV_CALL, as older assemblers write it
	auipc	ra, 0
	jalr	ra, 0(ra)
	call	mote_cb				# a function of the Mote image
	tail	far_func			# R_RISCV_CALL_PLT, another section of this object
.Lback:
	beq	a0, a1, ext_near		# R_RISCV_BRANCH
	bne	a0, a1, .Lback			# R_RISCV_BRANCH, local, backwards
	jal	ra, ext_near			# R_RISCV_JAL
	.option	push
	.option	rvc
	c.beqz	a0, ext_near			# R_RISCV_RVC_BRANCH
	c.bnez	a0, .Lback			# R_RISCV_RVC_BRANCH, backwards
	c.j	ext_near			# R_RISCV_RVC_JUMP
	c.nop
	.option	pop
	.p2align 4				# R_RISCV_ALIGN: 14 bytes of nops, some of them removed
aligned:
	lui	a4, %hi(shared_common)
	addi	a4, a4, %lo(shared_common)
	.p2align 3				# R_RISCV_ALIGN again, after the bytes removed above
aligned8:
	ret
	.size	rel_entry, . - rel_entry

	.weak	weak_missing
	.weak	weak_both
	.type	weak_both, @function
weak_both:
	ret

	.section .text.far, "ax", @progbits
	.type	far_func, @function
far_func:
	li	a0, 1
	ret

	.section .rodata, "a", @progbits
	.p2align 2
words:
	.word	ext_data			# R_RISCV_32
	.word	ext_data + 0x1234		# R_RISCV_32, an addend
	.word	ext_func
	.word	weak_missing			# undefined and weak: 0
	.word	weak_both			# rel_b's strong definition, not the weak one here
	.word	shared_common			# a common symbol
	.word	local_data			# a local symbol
	.word	abs_sym				# an absolute symbol
	.word	mote_cb				# a function of the Mote image
	.word	aligned - rel_entry		# R_RISCV_ADD32, R_RISCV_SUB32: a distance that shrinks
	.word	aligned8 - aligned
	.half	aligned8 - rel_entry		# R_RISCV_ADD16, R_RISCV_SUB16
	.byte	aligned - .Lback		# R_RISCV_ADD8, R_RISCV_SUB8
	.byte	0x5a
	.reloc	., R_RISCV_SET32, ext_data + 3	# R_RISCV_SET32
	.word	0
	.reloc	., R_RISCV_SET16, abs_sym	# R_RISCV_SET16: the low half
	.half	0
	.reloc	., R_RISCV_SET8, abs_sym	# R_RISCV_SET8: the low byte
	.byte	0
	.reloc	., R_RISCV_SET6, aligned8	# R_RISCV_SET6 and SUB6: a distance in the low six bits
	.reloc	., R_RISCV_SUB6, aligned
	.byte	0xc0
	.reloc	., R_RISCV_32_PCREL, ext_data	# R_RISCV_32_PCREL
	.word	0
	.reloc	., R_RISCV_NONE, ext_func	# R_RISCV_NONE: nothing
	.word	0x600df00d

	.data
	.p2align 2
local_data:
	.word	0x11111111
	.word	ext_func			# R_RISCV_32 from .data
	.word	local_bss

	.bss
	.p2align 2
local_bss:
	.space	12

	.comm	shared_common, 8, 4
