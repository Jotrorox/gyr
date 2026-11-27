// mote: ir --verify --after speed
// A capacity array's length while nothing that may change it runs
// (docs/passes.md §5.1, docs/host.md §17): read once before the loop
// (pass_lencse, then LICM), its elements a slice made there; the check of
// `xs[i]` below `xs.len()` proven by the facts about the length. A push
// to `b` in the second loop ends the facts about `b`, not about `a`, a
// fresh array of its own: a's length is still read before the loop, and
// b's after each push is what the push set (pass_memfwd).
static var N: u32 = 5

fn sum(xs: &[u32; >..]) -> u32 {
    var s: u32 = 0
    for i in 0..xs.len() { s +%= xs[i] + xs.len() as u32 }
    s
}

fn main() -> u8 {
    var a: [u32; >..] = []
    var b: [u32; >..] = []
    for i in 0..N { a.push(i) }
    var t = sum(&a)
    for i in 0..a.len() {
        b.push(a[i])
        t +%= (a.len() + b.len()) as u32
    }
    t as u8
}
