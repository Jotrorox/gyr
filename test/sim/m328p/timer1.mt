// mote: build --asm
// Timer/Counter1 of the ATmega328P in normal mode at clk/1 (docs/sim.md
// §8.3.1): compare A toggles PB0 and moves OCR1A 1000 counts on, so it
// comes every 1000 cycles without drift; compare B toggles PB1 once a
// wrap of the counter (OCR1B stays 0x8000); the overflow toggles PB2
// every 65 536 cycles. main copies TCNT1 (low byte first, the high one
// through TEMP) into GPIOR1:GPIOR2 forever. timer1.run.sim times it.
#[isr(TIMER1_COMPA)]
fn compa() {
    PINB = 0x01
    OCR1A = OCR1A +% 1000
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
    OCR1A = 1000
    OCR1B = 0x8000
    TIMSK1 = 0x07
    TCCR1B = 1
    loop {
        let t = TCNT1
        GPIOR1 = t as u8
        GPIOR2 = (t >> 8) as u8
    }
}
