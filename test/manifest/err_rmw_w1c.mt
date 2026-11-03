// mote: check --std ../../std --target attiny85
// Read-modify-writing a write-one-to-clear flag clears it (and, for the
// whole register, every other flag that is set). PINB is
// write-one-to-toggle, which has the same hazard.
use hal.devices.attiny85.{PINB, TIFR, USISR, WDTCR}

fn clear() {
    TIFR.tov0 = 1
    TIFR = 0x06
    WDTCR.wdie = 1
    PINB.pinb0 = 1
    // error@+1: cannot read-modify-write 'TIFR.tov0': it is write-one-to-clear, so writing back the value read clears it whenever it is set; write 'TIFR.tov0 = 1' to clear it
    TIFR.tov0 |= 1
    // error@+1: cannot read-modify-write 'TIFR.tov0': it is write-one-to-clear, so writing back the value read clears it whenever it is set; write 'TIFR.tov0 = 1' to clear it
    TIFR.tov0 = TIFR.tov0
    // error@+1: cannot read-modify-write 'TIFR': writing back the value read clears every bit of it that is set (tov0, tov1, ocf0b, ocf0a, ocf1b and ocf1a are write-one-to-clear); assign only the fields to change
    TIFR |= 0x02
    // error@+1: cannot read-modify-write 'USISR': writing back the value read clears every bit of it that is set (usipf, usioif and usisif are write-one-to-clear); assign only the fields to change
    USISR = USISR & 0xF0
    // error@+1: cannot read-modify-write 'PINB.pinb0': it is write-one-to-toggle, so writing back the value read toggles it whenever it is set; write 'PINB.pinb0 = 1' to toggle it
    PINB.pinb0 ^= 1
}
