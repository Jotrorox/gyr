// mote: check --std ../../std --target attiny85
// Field widths and reserved bits are facts: a constant must fit its
// field, a whole-register constant must leave reserved bits 0, and a
// register is never borrowed.
use hal.devices.attiny85.{PORTB, TCCR0B, TCNT0}

fn setup() {
    TCCR0B.cs0 = 7
    // error@+1: 8 does not fit in the 3-bit field 'TCCR0B.cs0'
    TCCR0B.cs0 = 8
    // error@+1: 2 does not fit in the 1-bit field 'PORTB.pb0'
    PORTB.pb0 = 2
    // error@+1: 0xFF sets reserved bits of 'PORTB' (mask 0xC0); write 0 there
    PORTB = 0xFF
    TCNT0 = 255
    // error@+1: '_' names reserved bits of 'PORTB', not a field
    PORTB._ = 1
    // error@+1: cannot borrow 'PORTB': registers are read and written directly, never through a reference
    let r = &PORTB
}
