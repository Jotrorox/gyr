@ The every-relocation fixture for Thumb, first object (docs/link.md §9):
@ one place per relocation type the linker applies, each naming a symbol
@ of rel_b.thumb.S, of this object or of the Mote image (mote_cb, which
@ build.sh's reference link gets from --defsym). Assembled for the
@ Cortex-M0+ and, with V8M defined, for the Cortex-M33, whose 32-bit
@ branches and MOVW/MOVT ARMv6-M does not have.

	.syntax unified
	.thumb
	.text
	.global	rel_entry
	.thumb_func
	.type	rel_entry, %function
rel_entry:
	bl	ext_func		@ R_ARM_THM_CALL: a Thumb function of rel_b
	bl	far_func		@ R_ARM_THM_CALL: one in another section of this object
	bl	mote_cb			@ R_ARM_THM_CALL: a function of the Mote image
	bl	weak_missing		@ R_ARM_THM_CALL: undefined and weak: the next instruction
	beq.n	ext_near		@ R_ARM_THM_JUMP8
	b.n	ext_near		@ R_ARM_THM_JUMP11
#ifdef V8M
	b.w	ext_func		@ R_ARM_THM_JUMP24
	beq.w	ext_func		@ R_ARM_THM_JUMP19
	movw	r0, #:lower16:ext_data	@ R_ARM_THM_MOVW_ABS_NC
	movt	r0, #:upper16:ext_data	@ R_ARM_THM_MOVT_ABS
	movw	r1, #:lower16:ext_func	@ R_ARM_THM_MOVW_ABS_NC of a function: bit 0 set
	movt	r1, #:upper16:ext_func	@ R_ARM_THM_MOVT_ABS
	movw	r2, #:lower16:(ext_data + 0x1234)	@ an addend in the instruction
	movt	r2, #:upper16:(ext_data + 0x1234)
#endif
	bx	lr
	.size	rel_entry, . - rel_entry

	.balign	4
words:
	.word	ext_data		@ R_ARM_ABS32
	.word	ext_func		@ R_ARM_ABS32 of a Thumb function: bit 0 set
	.word	ext_data + 0x1234	@ R_ARM_ABS32, the addend in the place
	.word	ext_data - .		@ R_ARM_REL32
	.word	ext_func - .		@ R_ARM_REL32 of a function
	.word	ext_func(target1)	@ R_ARM_TARGET1
	.reloc	., R_ARM_PREL31, ext_func	@ R_ARM_PREL31: bit 31 of the place is kept
	.word	0x80000000
	.word	weak_missing		@ R_ARM_ABS32, undefined and weak: 0
	.word	weak_both		@ R_ARM_ABS32: rel_b's strong definition, not the weak one here
	.word	shared_common		@ R_ARM_ABS32 of a common symbol
	.word	local_data		@ R_ARM_ABS32 through a section symbol
	.word	abs_sym			@ R_ARM_ABS32 of an absolute symbol
	.word	mote_cb			@ R_ARM_ABS32 of a function of the Mote image: bit 0 set
	.reloc	., R_ARM_NONE, ext_func	@ R_ARM_NONE: nothing
	.word	0x600df00d

	.weak	weak_missing
	.weak	weak_both
	.type	weak_both, %function
	.thumb_func
weak_both:
	bx	lr

	.section .text.far, "ax", %progbits
	.thumb_func
	.type	far_func, %function
far_func:
	movs	r0, #1
	bx	lr

	.section .rodata, "a", %progbits
	.balign	4
	.word	rel_entry		@ R_ARM_ABS32 from read-only data
	.word	local_data + 4

	.data
	.balign	4
local_data:
	.word	0x11111111
	.word	ext_func		@ R_ARM_ABS32 from .data
	.word	local_bss

	.bss
	.balign	4
local_bss:
	.space	12

	.comm	shared_common, 8, 4
