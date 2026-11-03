// mote: check
// error@+1: a function value cannot be stored; field 'f' has type fn(u8) -> u8
struct S { f: fn(u8) -> u8 }
