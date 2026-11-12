// mote: check
// The value may be the target's whole Result: an Err, an early Ok, or
// a call that gives one.
enum E { A, B }
fn other(x: u8) -> Result<u16, E> { if x == 9 { Err(E.B) } else { Ok(9) } }
fn step(x: u8) -> u8 {
    if x == 0 { return Err(E.A) from load }
    if x == 1 { return Ok(1) from load }
    if x > 200 { return other(x) from load }
    if x == 2 { return E.B from load }
    x
}
fn load(x: u8) -> Result<u16, E> { Ok(step(x) as u16) }
fn main() {
    let r = load(3)
}
