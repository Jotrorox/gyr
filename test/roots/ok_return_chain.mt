// mote: check --roots
// Summaries compose: outer returns what inner returns, which is its argument.
struct Pair { a: u8, b: u8 }

fn inner(p: &Pair) -> &u8 { &p.a }
fn outer(p: &Pair) -> &u8 { inner(p) }

fn main() -> u8 {
    let p = Pair { a: 1, b: 2 }
    outer(&p) +% 0
}
