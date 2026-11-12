// mote: build --asm
// Timer/Counter1 of the ATmega328P waking the core from idle sleep
// (docs/sim.md §8.3.1): normal mode at clk/8, compare A every 125 counts
// (1000 cycles), re-armed from its last match; main sleeps between the
// interrupts. timer1_sleep.run.sim times it.
use hal.cpu

#[isr(TIMER1_COMPA)]
fn compa() {
    PINB = 0x01
    OCR1A = OCR1A +% 125
}

fn main() -> never {
    DDRB = 0x01
    OCR1A = 125
    TIMSK1 = 0x02
    SMCR = 0x01
    TCCR1B = 2
    loop {
        cpu.cpu_sleep(false)
    }
}
