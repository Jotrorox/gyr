# The harness's entry (test/blob_osi/run.sh, docs/blob_osi.md §8): at the
# RV32 test machine's boot address, the stack at the top of its SRAM; stops
# at the ebreak with harness_main's result in a0 (0: every check held,
# else the first that did not) and its trace word in a1.
	.option norelax
	.text
	.globl	_start
_start:
	lui	sp, 0x20008
	call	harness_main
	lui	t0, %hi(trace)
	lw	a1, %lo(trace)(t0)
	ebreak
