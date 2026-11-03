// mote: check --layout
// Nested structs, aliases and bit fields.
type Byte = u8
struct Inner { a: u32 }
struct Outer { b: Byte, i: Inner, ctrl: bits(u8) { ready: 1, mode: 2, _: 5 } }
