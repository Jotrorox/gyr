// mote: check
// U+00E9 is two bytes in UTF-8, not one.
// error@+1: the string has 2 bytes but [u8; 1] holds exactly 1
const S: [u8; 1] = "\u{e9}"
