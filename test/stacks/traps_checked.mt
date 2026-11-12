// mote: size --traps
// checks_checked.mt's program under mote size --traps: the checked
// stack's declaration and push, and the max = compare, are stack traps
// (they share bounds' reason code on the part, docs/stacks.md §7).
fn main() {
    var xs: [u8; >..] = []
    var i: u8 = 0
    while i < 12 {
        xs.push(i *% 3)
        i += 1
    }
    var ys: [u8; >..] = [] max = 12
    for x in xs {
        if x > 10 { ys.push(x) }
    }
    assert(ys.len() == 8)
}
