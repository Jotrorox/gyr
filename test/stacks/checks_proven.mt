// mote: size --checks
// The per-push check is absent where growth is bounded (docs/stacks.md
// §4): every count here is proven, so no data-stack check remains, and
// mote size --checks lists none (the index checks the passes cannot prove
// are the only ones). checks_checked.mt is the same program with one
// loop whose trips are not known.
fn main() {
    var xs: [u8; >..] = []
    for i in 0..12 { xs.push(i *% 3) }
    var ys: [u8; >..] = []
    for x in xs {
        if x > 10 { ys.push(x) }
    }
    assert(ys.len() == 8)
}
