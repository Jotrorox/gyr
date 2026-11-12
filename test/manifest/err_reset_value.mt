// mote: check
// Reset values that are not a register's (docs/manifest.md §15),
// reported by the type checker.

// error@+1: register 'A' is 1 byte wide; its reset value 256 does not fit
#[reset(256)]
reg A @0x50 : u8

// error@+1: the reset value of register 'B' is an integer literal
#[reset(A)]
reg B @0x51 : bits(u8) { a: 4, b: 4 }

#[reset(0xFFFF)]
reg C @0x52 : u16
