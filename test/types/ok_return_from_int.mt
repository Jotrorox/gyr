// mote: check
// An integer error type takes a literal, typed by the error it becomes.
fn step(x: u8) -> u8 {
    if x == 0 { return 3 from load }
    x
}
fn load(x: u8) -> Result<u16, u8> { Ok(step(x) as u16) }
fn main() {
    let r = load(5)
}
