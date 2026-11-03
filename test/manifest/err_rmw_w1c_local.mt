// mote: check --std ../../std --target attiny85
// A value read from a write-one-to-clear register and written back through
// a local clears the flags as surely as 'TIFR = TIFR' does.
use hal.devices.attiny85.{PORTB, TIFR}

fn through_local() {
    let t = TIFR
    // error@+1: cannot read-modify-write 'TIFR': writing back the value read clears every bit of it that is set (tov0, tov1, ocf0b, ocf0a, ocf1b and ocf1a are write-one-to-clear); assign only the fields to change
    TIFR = t
}

fn through_two_locals() {
    let a = TIFR as u8
    var b = a | 2
    b &= 0xFE
    // error@+1: cannot read-modify-write 'TIFR': writing back the value read clears every bit of it that is set (tov0, tov1, ocf0b, ocf0a, ocf1b and ocf1a are write-one-to-clear); assign only the fields to change
    TIFR = b
}

fn field_through_local() {
    let f = TIFR.tov0
    // error@+1: cannot read-modify-write 'TIFR.tov0': it is write-one-to-clear, so writing back the value read clears it whenever it is set; write 'TIFR.tov0 = 1' to clear it
    TIFR.tov0 = f
}

fn fine() {
    // Copying a read-write register through a local is a plain write.
    let p = PORTB
    PORTB = p
    // A local that never held a register value.
    let m: u8 = 0x02
    TIFR = m
}
