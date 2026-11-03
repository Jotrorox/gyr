// mote: check
// Byte literals in patterns.
fn kind(c: u8) -> u8 {
    match c {
        b'0'..b'9' => 1,
        b' ' | b'\t' => 2,
        _ => 0,
    }
}
