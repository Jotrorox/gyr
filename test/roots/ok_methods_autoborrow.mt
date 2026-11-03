// mote: check --roots
// A method call borrows its receiver for a reference parameter.
struct Counter { n: u8, hits: [u8; ..4] }

fn count(c: &mut Counter) -> &u8 {
    c.n +%= 1
    &c.n
}

fn main() -> u8 {
    var c = Counter { n: 0, hits: [] }
    let r = c.count()
    r +% 0
}
