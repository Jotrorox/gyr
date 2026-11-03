// mote: check
// error@+1: bits() needs an unsigned integer base, not i8
struct R { r: bits(i8) { a: 1 } }
