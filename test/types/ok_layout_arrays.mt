// mote: check --layout
// [T; ..N] carries its length inline; references are two bytes.
struct B { n: u8, data: [u8; ..8], big: [u16; ..300] }
struct V { r: &u8, s: &[u8], o: ?&u8 }
