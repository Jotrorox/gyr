// mote: check
// assert(c) takes one bool and is a statement of type (); a false c traps
// with reason assert at the call (docs/tools.md §2.3).
fn half(x: u8) -> u8 {
    assert(x % 2 == 0)
    x / 2
}

fn main() -> u8 {
    let ok: bool = half(4) == 2
    assert(ok)
    half(8)
}
