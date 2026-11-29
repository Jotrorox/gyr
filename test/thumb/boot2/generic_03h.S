@ The pico-sdk's boot2_generic_03h.S (src/rp2040/boot_stage2/, with
@ exit_from_boot2.S; BSD-3-Clause) with its constants written out, for GNU
@ as: test/uf2.sh assembles it, when arm-none-eabi-as is there, and compares
@ its bytes with the second stage gyr builds from
@ std/hal/devices/rp2040/boot2.gyr (docs/thumb.md §14).
.syntax unified
.cpu cortex-m0plus
.thumb
.section .text
_stage2_boot:
    push {lr}
    ldr r3, =0x18000000
    movs r1, #0
    str r1, [r3, #8]
    movs r1, #4
    str r1, [r3, #0x14]
    ldr r1, =0x001f0300
    str r1, [r3, #0]
    ldr r1, =0x03000218
    ldr r0, =0x180000f4
    str r1, [r0]
    movs r1, #0
    str r1, [r3, #4]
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
.ltorg
