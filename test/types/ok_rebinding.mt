// mote: check
// A later let may reuse a name.
fn f() -> u8 {
    let q: u8 = 1
    let q = q + 1
    q
}
