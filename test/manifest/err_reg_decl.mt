// mote: check
// Mistakes in reg declarations, reported by the type checker.

// error@+1: unknown access kind 'rx'; expected rw, ro, wo, w1c, w1t or w1s
reg A @0x50 : u8 access rx

// error@+1: register 'B' has no field 'c'
reg B @0x51 : bits(u8) { a: 4, b: 4 } access { c: ro }

// error@+1: the access of 'C.a' is given twice
reg C @0x52 : bits(u8) { a: 4, b: 4 } access { a: ro, a: wo }

// error@+1: register 'D' has no fields; give its access as 'access KIND'
reg D @0x53 : u8 access { a: ro }

// error@+1: a register's type is an unsigned integer or bits(uN) { ... }, not i8
reg E @0x54 : i8

// error@+1: duplicate definition of 'a'
reg F @0x55 : bits(u8) { a: 4, a: 4 }

// error@+1: bit fields take 9 bits but u8 has 8
reg G @0x56 : bits(u8) { a0..a7: 1, b: 1 }
