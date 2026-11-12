// mote: build --asm
// The ATtiny85's Timer/Counter1 with CTC1 (docs/sim.md §8.3.2): cleared
// after OCR1C = 99 at clk/16 (cs1 = 5), so it wraps every 100 counts, 1600
// cycles, and TOV1 is set there (PB2 toggles); compare A at 50 toggles PB0
// at the same period, half a wrap later. timer1_ctc.run.sim times it.
#[isr(TIMER1_COMPA)]
fn compa() {
    PINB = 0x01
}

#[isr(TIMER1_OVF)]
fn ovf() {
    PINB = 0x04
}

fn main() -> never {
    DDRB = 0x07
    OCR1C = 99
    OCR1A = 50
    TIMSK = 0x44
    TCCR1 = 0x85
    loop {}
}
