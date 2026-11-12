// mote: size --stacks
// A function that returns a growing array builds it in place in its
// caller's variable (docs/stacks.md §2): 'squares' returns its local
// 'out', which is 'sq' of main, on main's stack; its own scratch array
// 'tmp' goes above it, and 'out' is pushed while 'tmp' is live, so tmp
// gets a stack of its own. The count of 'sq' is the callee's: 6.
fn squares(n: u8) -> [u16; >..] {
    var tmp: [u8; >..] = []
    var out: [u16; >..] = []
    for i in 0..6 {
        if i < n {
            tmp.push(i)
            out.push((i as u16) * (i as u16))
        }
    }
    out
}

fn main() {
    var sq = squares(5)
    assert(sq.len() == 5)
    assert(sq[4] == 16)
    sq.push(99)
    let more: [u16; >..] = squares(2)
    assert(more.len() == 2)
    assert(sq[5] == 99)
}
