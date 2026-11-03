// mote: check
// Loads from flash are fine; a &[T] parameter takes any space.
const TABLE: [u8; 4] in flash = [1, 2, 3, 4]
fn sum(xs: &[u8]) -> u8 {
    var t: u8 = 0
    for x in xs { t +%= x }
    t
}

fn get(i: u8) -> u8 { TABLE[i] }
fn total() -> u8 { sum(&TABLE) }
