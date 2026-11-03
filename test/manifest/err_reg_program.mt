// mote: check --std ../../std --target attiny85
// Registers a program or driver declares are held to the device's memory
// map like the manifest's own: inside its I/O memory, overlapping none.
reg SPARE @0x3C : u8

// error@+1: register 'LOW' at 0x0010 is outside the I/O memory of attiny85, 0x0020..0x005F
reg LOW @0x10 : u8

// error@+1: register 'INRAM' at 0x0200 is outside the I/O memory of attiny85, 0x0020..0x005F
reg INRAM @0x200 : u8

// error@+1: register 'ALIAS' at 0x0038 overlaps 'PORTB' at 0x0038
reg ALIAS @0x38 : bits(u8) { b0: 1, _: 7 }

fn main() {
    SPARE = 1
    ALIAS.b0 = 1
}
