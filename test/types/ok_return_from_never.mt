// mote: check
// A function that only ever returns from its target is `-> never`.
enum E { Bad, Worse }
fn fail(e: E) -> never {
    return e from load
}
fn step(x: u8) -> u8 {
    if x == 0 { fail(E.Bad) }
    if x == 1 { fail(E.Worse) }
    x
}
fn load(x: u8) -> Result<u8, E> { Ok(step(x)) }
fn main() {
    let r = load(5)
}
