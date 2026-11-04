// mote: ir --after lower --std ../../std --target attiny85 --verify
// Registers are read and written by address in the io space. A field
// write is one field_rmw carrying the address, the field's mask, shift
// and width, and `keep`: the register's other rw bits. A w1c flag such as
// TIFR.tov0 keeps nothing, so clearing it never writes the other flags
// back; whether a one-bit write becomes sbi/cbi is the backend's choice.
use hal.devices.attiny85.{DDRB, PINB, PORTB, TCCR0B, TCNT0, TIFR, TIMSK, USISR}

fn setup() {
    DDRB.ddb0 = 1
    DDRB = 0x3F
    PORTB = 0x00
    PORTB.pb0 = 1
    PORTB.pb1 ^= 1
    PORTB |= 0x04
    PORTB = PORTB & 0x3E
    TCCR0B.cs0 = 0b101
    TCNT0 = 0
    TIMSK.toie0 = 1
    TIFR.tov0 = 1
    PINB.pinb0 = 1
}

fn level() -> u8 {
    let raw = PINB as u8
    if PINB.pinb2 == 0 { return 0 }
    let t: u8 = TCNT0 +% 1
    let flags: u8 = TIFR.tov0 | USISR.usioif
    raw & t & flags
}

fn blink(on: bool) {
    PORTB.pb3 = on as u8
}
