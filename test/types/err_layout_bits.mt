// mote: check
// error@+1: bit fields take 9 bits but u8 has 8
struct Reg { r: bits(u8) { a: 4, b: 5 } }
