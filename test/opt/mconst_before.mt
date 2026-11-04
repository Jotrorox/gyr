// mote: ir --after mono --std ../../std --target attiny85
// The program of mconst.mt after monomorphisation, before constant
// propagation: the Pin reaches led_init through a flash constant copied
// into a slot, its bit is a load, the masks are shifts at run time.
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
