// mote: check
// The result of outer(&p) is rooted at p, a local of 'bad'.
struct Pair { a: u8, b: u8 }

fn inner(p: &Pair) -> &u8 { &p.a }
fn outer(p: &Pair) -> &u8 { inner(p) }

fn bad() -> &u8 {
    let p = Pair { a: 1, b: 2 }
    // error@+1: cannot return a reference to local 'p' from 'bad': it ends when 'bad' returns
    outer(&p)
}
