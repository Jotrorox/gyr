// mote: check
// A \u{...} escape is as many bytes as its UTF-8 encoding.
const A: [u8; 1] = "\u{42}"
const B: [u8; 2] = "\u{e9}"
const C: [u8; 3] = "\u{20ac}"
const D: [u8; 4] = "\u{1F600}"
const E: [u8; 7] = "x\u{e9}\x41\u{20ac}"
