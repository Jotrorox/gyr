// mote: build --sim --target attiny85 --asm
// Delays (docs/avr.md §6.8): d.spin() with a constant duration is a loop
// of exactly ⌈d × clock / 10^9⌉ cycles, in the smallest form that holds
// the count; with a duration known only at run time it calls __spin,
// which counts in passes of 10 cycles. Each delay sits between two
// toggles of PB0 (sbi PINB, 2 cycles, the pin changing at its end), so the
// time between two toggles is the delay plus 2; delay.run.sim checks them.
const TWO_MS: Duration = 2.ms()
static var d: Duration = TWO_MS

fn main() {
    DDRB.ddb0 = 1
    PINB.pinb0 = 1
    3.us().spin()        // 3 cycles: rjmp .+0, nop
    PINB.pinb0 = 1
    100.us().spin()      // 1-byte counter: 33 passes of 3, and a nop
    PINB.pinb0 = 1
    1.ms().spin()        // 2-byte counter: 249 passes of 4, +1, and 3 of padding
    PINB.pinb0 = 1
    300.ms().spin()      // 3-byte counter: 59 999 passes of 5, +2, and 3 of padding
    PINB.pinb0 = 1
    d.spin()             // at run time: 201 passes of __spin
    PINB.pinb0 = 1
}
