; Every instruction form the decoder prints, for disasm.sim: its
; disassembly must equal what avr-objdump -D -m avr25 prints for disasm.hex.
 add r0, r0
 add r31, r31
 add r5, r17
 add r16, r3
 add r31, r0
 add r0, r31
 adc r0, r0
 adc r31, r31
 adc r5, r17
 adc r16, r3
 adc r31, r0
 adc r0, r31
 sub r0, r0
 sub r31, r31
 sub r5, r17
 sub r16, r3
 sub r31, r0
 sub r0, r31
 sbc r0, r0
 sbc r31, r31
 sbc r5, r17
 sbc r16, r3
 sbc r31, r0
 sbc r0, r31
 and r0, r0
 and r31, r31
 and r5, r17
 and r16, r3
 and r31, r0
 and r0, r31
 or r0, r0
 or r31, r31
 or r5, r17
 or r16, r3
 or r31, r0
 or r0, r31
 eor r0, r0
 eor r31, r31
 eor r5, r17
 eor r16, r3
 eor r31, r0
 eor r0, r31
 cp r0, r0
 cp r31, r31
 cp r5, r17
 cp r16, r3
 cp r31, r0
 cp r0, r31
 cpc r0, r0
 cpc r31, r31
 cpc r5, r17
 cpc r16, r3
 cpc r31, r0
 cpc r0, r31
 cpse r0, r0
 cpse r31, r31
 cpse r5, r17
 cpse r16, r3
 cpse r31, r0
 cpse r0, r31
 mov r0, r0
 mov r31, r31
 mov r5, r17
 mov r16, r3
 mov r31, r0
 mov r0, r31
 cpi r16, 0x00
 cpi r31, 0xFF
 cpi r20, 0x0F
 cpi r17, 0xA5
 sbci r16, 0x00
 sbci r31, 0xFF
 sbci r20, 0x0F
 sbci r17, 0xA5
 subi r16, 0x00
 subi r31, 0xFF
 subi r20, 0x0F
 subi r17, 0xA5
 ori r16, 0x00
 ori r31, 0xFF
 ori r20, 0x0F
 ori r17, 0xA5
 andi r16, 0x00
 andi r31, 0xFF
 andi r20, 0x0F
 andi r17, 0xA5
 ldi r16, 0x00
 ldi r31, 0xFF
 ldi r20, 0x0F
 ldi r17, 0xA5
 movw r0, r0
 movw r30, r2
 movw r24, r26
 com r0
 com r1
 com r16
 com r31
 neg r0
 neg r1
 neg r16
 neg r31
 swap r0
 swap r1
 swap r16
 swap r31
 inc r0
 inc r1
 inc r16
 inc r31
 asr r0
 asr r1
 asr r16
 asr r31
 lsr r0
 lsr r1
 lsr r16
 lsr r31
 ror r0
 ror r1
 ror r16
 ror r31
 dec r0
 dec r1
 dec r16
 dec r31
 push r0
 push r1
 push r16
 push r31
 pop r0
 pop r1
 pop r16
 pop r31
 ld r0, X
 st X, r0
 ld r16, X
 st X, r16
 ld r0, X+
 st X+, r0
 ld r16, X+
 st X+, r16
 ld r0, -X
 st -X, r0
 ld r16, -X
 st -X, r16
 ld r0, Y+
 st Y+, r0
 ld r16, Y+
 st Y+, r16
 ld r0, -Y
 st -Y, r0
 ld r16, -Y
 st -Y, r16
 ld r0, Z+
 st Z+, r0
 ld r16, Z+
 st Z+, r16
 ld r0, -Z
 st -Z, r0
 ld r16, -Z
 st -Z, r16
 ld r0, Y
 st Y, r0
 ld r16, Y
 st Y, r16
 ld r0, Z
 st Z, r0
 ld r16, Z
 st Z, r16
 ldd r3, Y+1
 std Y+1, r29
 ldd r3, Y+7
 std Y+7, r29
 ldd r3, Y+8
 std Y+8, r29
 ldd r3, Y+32
 std Y+32, r29
 ldd r3, Y+63
 std Y+63, r29
 ldd r3, Z+1
 std Z+1, r29
 ldd r3, Z+7
 std Z+7, r29
 ldd r3, Z+8
 std Z+8, r29
 ldd r3, Z+32
 std Z+32, r29
 ldd r3, Z+63
 std Z+63, r29
 lds r9, 0x0060
 sts 0x0060, r9
 lds r9, 0x025F
 sts 0x025F, r9
 lds r9, 0x0000
 sts 0x0000, r9
 lds r9, 0xFFFF
 sts 0xFFFF, r9
 lpm
 lpm r16, Z
 lpm r0, Z+
 lpm r29, Z+
 in r5, 0x00
 out 0x00, r5
 in r5, 0x3f
 out 0x3f, r5
 in r5, 0x17
 out 0x17, r5
 in r5, 0x20
 out 0x20, r5
 sbi 0x00, 0
 cbi 0x00, 0
 sbic 0x00, 0
 sbis 0x00, 0
 sbi 0x00, 7
 cbi 0x00, 7
 sbic 0x00, 7
 sbis 0x00, 7
 sbi 0x1f, 0
 cbi 0x1f, 0
 sbic 0x1f, 0
 sbis 0x1f, 0
 sbi 0x1f, 7
 cbi 0x1f, 7
 sbic 0x1f, 7
 sbis 0x1f, 7
 sbi 0x18, 0
 cbi 0x18, 0
 sbic 0x18, 0
 sbis 0x18, 0
 sbi 0x18, 7
 cbi 0x18, 7
 sbic 0x18, 7
 sbis 0x18, 7
 sbrc r0, 0
 sbrc r31, 7
 sbrc r16, 3
 sbrs r0, 0
 sbrs r31, 7
 sbrs r16, 3
 bld r0, 0
 bld r31, 7
 bld r16, 3
 bst r0, 0
 bst r31, 7
 bst r16, 3
 adiw r24, 0x00
 sbiw r24, 0x00
 adiw r24, 0x01
 sbiw r24, 0x01
 adiw r24, 0x3f
 sbiw r24, 0x3f
 adiw r26, 0x00
 sbiw r26, 0x00
 adiw r26, 0x01
 sbiw r26, 0x01
 adiw r26, 0x3f
 sbiw r26, 0x3f
 adiw r28, 0x00
 sbiw r28, 0x00
 adiw r28, 0x01
 sbiw r28, 0x01
 adiw r28, 0x3f
 sbiw r28, 0x3f
 adiw r30, 0x00
 sbiw r30, 0x00
 adiw r30, 0x01
 sbiw r30, 0x01
 adiw r30, 0x3f
 sbiw r30, 0x3f
 bset 0
 bclr 0
 bset 1
 bclr 1
 bset 2
 bclr 2
 bset 3
 bclr 3
 bset 4
 bclr 4
 bset 5
 bclr 5
 bset 6
 bclr 6
 bset 7
 bclr 7
 ret
 reti
 sleep
 break
 wdr
 ijmp
 icall
 nop
 spm
 brbs 0, .+0
 brbc 0, .+0
 brbs 1, .+0
 brbc 1, .+0
 brbs 2, .+0
 brbc 2, .+0
 brbs 3, .+0
 brbc 3, .+0
 brbs 4, .+0
 brbc 4, .+0
 brbs 5, .+0
 brbc 5, .+0
 brbs 6, .+0
 brbc 6, .+0
 brbs 7, .+0
 brbc 7, .+0
 brbs 0, .+2
 brbc 0, .+2
 brbs 1, .+2
 brbc 1, .+2
 brbs 2, .+2
 brbc 2, .+2
 brbs 3, .+2
 brbc 3, .+2
 brbs 4, .+2
 brbc 4, .+2
 brbs 5, .+2
 brbc 5, .+2
 brbs 6, .+2
 brbc 6, .+2
 brbs 7, .+2
 brbc 7, .+2
 brbs 0, .-2
 brbc 0, .-2
 brbs 1, .-2
 brbc 1, .-2
 brbs 2, .-2
 brbc 2, .-2
 brbs 3, .-2
 brbc 3, .-2
 brbs 4, .-2
 brbc 4, .-2
 brbs 5, .-2
 brbc 5, .-2
 brbs 6, .-2
 brbc 6, .-2
 brbs 7, .-2
 brbc 7, .-2
 brbs 0, .+126
 brbc 0, .+126
 brbs 1, .+126
 brbc 1, .+126
 brbs 2, .+126
 brbc 2, .+126
 brbs 3, .+126
 brbc 3, .+126
 brbs 4, .+126
 brbc 4, .+126
 brbs 5, .+126
 brbc 5, .+126
 brbs 6, .+126
 brbc 6, .+126
 brbs 7, .+126
 brbc 7, .+126
 brbs 0, .-128
 brbc 0, .-128
 brbs 1, .-128
 brbc 1, .-128
 brbs 2, .-128
 brbc 2, .-128
 brbs 3, .-128
 brbc 3, .-128
 brbs 4, .-128
 brbc 4, .-128
 brbs 5, .-128
 brbc 5, .-128
 brbs 6, .-128
 brbc 6, .-128
 brbs 7, .-128
 brbc 7, .-128
 brbs 0, .+64
 brbc 0, .+64
 brbs 1, .+64
 brbc 1, .+64
 brbs 2, .+64
 brbc 2, .+64
 brbs 3, .+64
 brbc 3, .+64
 brbs 4, .+64
 brbc 4, .+64
 brbs 5, .+64
 brbc 5, .+64
 brbs 6, .+64
 brbc 6, .+64
 brbs 7, .+64
 brbc 7, .+64
 rjmp .+0
 rcall .+0
 rjmp .+2
 rcall .+2
 rjmp .-2
 rcall .-2
 rjmp .+4094
 rcall .+4094
 rjmp .-4096
 rcall .-4096
 rjmp .+100
 rcall .+100
