@ The pico-sdk's boot2_w25q080.S (src/rp2040/boot_stage2/, with exit_from_boot2.S,
@ wait_ssi_ready.S and read_flash_sreg.S; BSD-3-Clause) with its constants
@ written out, for GNU as: test/uf2.sh assembles it, when arm-none-eabi-as is
@ there, and compares its bytes with the second stage mote builds from
@ std/hal/devices/rp2040/boot2.mt (docs/thumb.md §14).
.syntax unified
.cpu cortex-m0plus
.thumb
.section .text
_stage2_boot:
    push {lr}
    ldr r3, =0x40020000
    movs r0, #0x21
    str r0, [r3, #4]
    ldr r0, [r3, #8]
    movs r1, #2
    bics r0, r1
    str r0, [r3, #8]
    str r0, [r3, #0xc]
    str r0, [r3, #0x10]
    str r0, [r3, #0x14]
    ldr r3, =0x18000000
    movs r1, #0
    str r1, [r3, #8]
    movs r1, #2
    str r1, [r3, #0x14]
    movs r1, #1
    movs r2, #0xf0
    str r1, [r3, r2]
    ldr r1, =0x70000
    str r1, [r3, #0]
    movs r1, #1
    str r1, [r3, #8]
    movs r0, #0x35
    bl read_flash_sreg
    movs r2, #2
    cmp r0, r2
    beq skip_sreg_programming
    movs r1, #6
    str r1, [r3, #0x60]
    bl wait_ssi_ready
    ldr r1, [r3, #0x60]
    movs r1, #1
    str r1, [r3, #0x60]
    movs r0, #0
    str r0, [r3, #0x60]
    str r2, [r3, #0x60]
    bl wait_ssi_ready
    ldr r1, [r3, #0x60]
    ldr r1, [r3, #0x60]
    ldr r1, [r3, #0x60]
1:
    movs r0, #5
    bl read_flash_sreg
    movs r1, #1
    tst r0, r1
    bne 1b
skip_sreg_programming:
    movs r1, #0
    str r1, [r3, #8]
    ldr r1, =0x005F0300
    str r1, [r3, #0]
    movs r1, #0
    str r1, [r3, #4]
    ldr r1, =0x2221
    ldr r0, =0x180000f4
    str r1, [r0]
    movs r1, #1
    str r1, [r3, #8]
    movs r1, #0xeb
    str r1, [r3, #0x60]
    movs r1, #0xa0
    str r1, [r3, #0x60]
    bl wait_ssi_ready
    movs r1, #0
    str r1, [r3, #8]
    ldr r1, =0xa0002022
    ldr r0, =0x180000f4
    str r1, [r0]
    movs r1, #1
    str r1, [r3, #8]
check_return:
    pop {r0}
    cmp r0, #0
    beq vector_into_flash
    bx r0
vector_into_flash:
    ldr r0, =0x10000100
    ldr r1, =0xe000ed08
    str r0, [r1]
    ldmia r0, {r0, r1}
    msr msp, r0
    bx r1
wait_ssi_ready:
    push {r0, r1, lr}
1:
    ldr r1, [r3, #0x28]
    movs r0, #4
    tst r1, r0
    beq 1b
    movs r0, #1
    tst r1, r0
    bne 1b
    pop {r0, r1, pc}
read_flash_sreg:
    push {r1, lr}
    str r0, [r3, #0x60]
    str r0, [r3, #0x60]
    bl wait_ssi_ready
    ldr r0, [r3, #0x60]
    ldr r0, [r3, #0x60]
    pop {r1, pc}
.ltorg
