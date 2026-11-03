// mote: check
// b'x' is a u8.
fn upper(c: u8) -> u8 { if c >= b'a' && c <= b'z' { c - 32 } else { c } }
fn nl() -> u8 { b'\n' }
