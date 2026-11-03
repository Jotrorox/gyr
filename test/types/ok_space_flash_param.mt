// mote: check
// A parameter that names a space takes only that space.
const TABLE: [u8; 4] in flash = [1, 2, 3, 4]

fn first(xs: &flash [u8]) -> u8 { xs[0] }
fn f() -> u8 { first(&TABLE) +% first("abc") }
