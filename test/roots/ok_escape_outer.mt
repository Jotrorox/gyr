// mote: check
// A block may yield a reference to something outside it.
fn main(c: bool) -> u8 {
    let x: u8 = 1
    let y: u8 = 2
    let r = { if c { &x } else { &y } }
    let s = match c {
        true => &x,
        false => &y,
    }
    r +% s
}
