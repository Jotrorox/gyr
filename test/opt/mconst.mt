// mote: ir --after mconst --std ../../std --target attiny85
// Manifest constant propagation (docs/passes.md §4); mconst_before.mt is
// the same program before the pass. LED is a Pin constant: handed to the
// #[claim] function led_init, and on to set_low, its fields fold into
// immediates there, so `DDRB |= 1 << p.bit` becomes one field_rmw with an
// immediate mask (an sbi for the backend) and so does `PORTB &= ~(…)`.
// DEVICE.clock (F_CPU, 1 MHz) folds through prescaler's parameter and its
// branches, so TCCR0B.cs0 gets an immediate, and the mask from PB0.bit
// makes `PORTB |= mask` one field_rmw as well.
use hal.devices.attiny85.{DDRB, PORTB, TCCR0B, PB0, PB3, DEVICE}
use hal.device.Pin

const LED: Pin = PB3

fn set_low(p: Pin) {
    PORTB = PORTB & ~(1 << p.bit)
}

#[claim(p)]
fn led_init(p: Pin) {
    DDRB = DDRB | (1 << p.bit)
    set_low(p)
}

fn prescaler(clock: Frequency) -> u8 {
    if clock > 8.mhz() { 0b101 } else if clock > 1.mhz() { 0b100 } else { 0b011 }
}

fn main() -> never {
    led_init(LED)
    TCCR0B.cs0 = prescaler(DEVICE.clock)
    let mask: u8 = 1 << PB0.bit
    PORTB = PORTB | mask
    loop {}
}
