// mote: build --asm
// Timer/Counter1 of the ATmega328P in CTC mode on OCR1A (WGM 4) at clk/1
// (docs/sim.md §8.3.1): TCNT1 = 0x1234 goes through TEMP (high byte
// first) and reads back the same way (the low byte latches the high one);
// then OCR1A = 499 clears the count every 500 cycles and compare A toggles
// PB0. timer1_ctc.run.sim times it.
#[isr(TIMER1_COMPA)]
fn compa() {
    PINB = 0x01
}

fn main() -> never {
    DDRB = 0x01
    TCNT1 = 0x1234
    let t = TCNT1
    GPIOR1 = t as u8
    GPIOR2 = (t >> 8) as u8
    OCR1A = 499
    TCNT1 = 0
    TIMSK1 = 0x02
    TCCR1B = 0x09
    loop {}
}
