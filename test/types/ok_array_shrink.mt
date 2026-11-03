// mote: check
// A grow-shrink array pops and clears.
fn f() -> u8 {
    var s: [u8; >..<] = []
    s.push(1)
    s.push(2)
    let top = s.pop()
    s.clear()
    top.unwrap_or(0)
}
