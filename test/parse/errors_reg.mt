// mote: parse
// Malformed register declarations.

// error@+1: a field range names fields that differ only in a trailing number, as in pb0..pb5
reg A @0x50 : bits(u8) { pb0..pc5: 1 }

// error@+1: a field range counts up, by at most 64 fields: pb5..pb0
reg B @0x51 : bits(u8) { pb5..pb0: 1 }

// error@+1: expected '@' and the register's address, found identifier 'x'
reg C x : u8

// error@+1: expected an access kind (rw, ro, wo, w1c, w1t) or '{', found integer literal
reg D @0x53 : u8 access 3
