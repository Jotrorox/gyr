// mote: check
// Integers: ranges and constants, then a wildcard.
const LIMIT: i16 = 85
fn f(c: i16) -> u8 {
    match c {
        LIMIT => 3,
        0..20 => 1,
        -40..0 => 0,
        _ => 2,
    }
}
