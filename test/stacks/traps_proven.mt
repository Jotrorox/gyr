// mote: size --traps
// checks_proven.mt's program under mote size --traps (docs/stacks.md §4):
// every growth is bounded, so no push has a trap site, and the only trap
// left is the assert's.
fn main() {
    var xs: [u8; >..] = []
    for i in 0..12 { xs.push(i *% 3) }
    var ys: [u8; >..] = []
    for x in xs {
        if x > 10 { ys.push(x) }
    }
    assert(ys.len() == 8)
}
