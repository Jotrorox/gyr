@ Thread mode on the PSP (docs/sim_cm.md §3, §4, §9.5): CONTROL.SPSEL
@ switches the stack, an SVC from it stacks its frame on the PSP with
@ EXC_RETURN 0xfffffffd while the handler runs on the MSP, and the return
@ goes back to the PSP. The report's watermark has a line per stack.
	.include "vectors.inc"
	.equ save, 0x20000000
	.equ nmi, unused
	.equ hardfault, unused
	.equ pendsv, unused
	.equ systick, unused
	.equ irq0, unused
	.equ irq1, unused
	.equ irq2, unused
	.equ irq3, unused
	.equ irq4, unused
	.equ irq5, unused
reset:
	ldr r0, =0x20004000
	msr PSP, r0
	movs r0, #2
	msr CONTROL, r0         @ SPSEL: Thread mode uses the PSP
	isb
	movs r4, #4
	push {r4, r5, r6, r7}   @ on the PSP: 0x20003ff0
	svc 0                   @ the frame at 0x20003fd0
	pop {r4, r5, r6, r7}
	mrs r0, CONTROL         @ 2 again after the return
	movs r1, #0
	msr CONTROL, r1         @ back to the MSP
	isb
	mrs r2, PSP             @ 0x20004000
	mov r3, sp              @ 0x20008000
	bkpt 0
svcall:
	push {r4, lr}           @ on the MSP: 0x20007ff8
	ldr r0, =save
	mov r1, lr
	str r1, [r0]            @ 0xfffffffd
	mrs r1, PSP
	str r1, [r0, #4]        @ 0x20003fd0
	mov r1, sp
	str r1, [r0, #8]        @ 0x20007ff8
	mrs r1, CONTROL
	str r1, [r0, #12]       @ 0: SPSEL is cleared in Handler mode
	pop {r4, pc}
unused:
	bkpt 1
	.ltorg
