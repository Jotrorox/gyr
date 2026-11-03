// mote: parse
// Register declarations: a field range expands to one field per name,
// the access clause takes a kind for the whole register, entries for
// single fields (ranges too), or both.
pub reg PORTB @0x38 : bits(u8) { pb0..pb5: 1, _: 2 }
reg PINB @0x36 : bits(u8) { pinb0..pinb5: 1, _: 2 } access w1t
reg TCNT0 @0x52 : u8
reg USIBR @IO_BASE + 0x10 : u8 access ro
reg USISR @0x2E : bits(u8) {
    usicnt: 4
    usidc: 1
    usipf: 1
    usioif: 1
    usisif: 1
} access { usidc: ro, usipf: w1c }
reg MIXED @0x50 : bits(u8) { a00..a03: 1, b: 4 } access w1c { a00..a01: rw }
const IO_BASE = 0x20
