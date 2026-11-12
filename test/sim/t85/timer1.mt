// mote: build --asm
// The ATtiny85's Timer/Counter1 in normal mode at clk/8 (cs1 = 4, docs/
// sim.md §8.3.2): compare A toggles PB0 and moves OCR1A 100 counts on, so
// it comes every 800 cycles; compare B toggles PB1 once a wrap of the 8-bit
// counter (OCR1B stays 0x80), every 2048 cycles; the overflow toggles PB2
// every 2048 cycles too, half a wrap after B. timer1.run.sim times it.
#[isr(TIMER1_COMPA)]
fn compa() {
    PINB = 0x01
    OCR1A = OCR1A +% 100
}

#[isr(TIMER1_COMPB)]
fn compb() {
    PINB = 0x02
}

#[isr(TIMER1_OVF)]
fn ovf() {
    PINB = 0x04
}

fn main() -> never {
    DDRB = 0x07
    OCR1A = 100
    OCR1B = 0x80
    TIMSK = 0x64
    TCCR1 = 4
    loop {}
}
