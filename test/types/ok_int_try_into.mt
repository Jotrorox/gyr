// mote: check
// Narrowing that can fail: .try_into() gives an Option.
fn small(big: u16) -> u8 {
    let n: Option<u8> = big.try_into()
    n.unwrap_or(255)
}
