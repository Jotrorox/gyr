// mote: ir --verify --after speed
// An Option<&T> in a slot as a register (docs/host.md §17, pass_niche):
// chain makes the Option of its node's next link, matches it and copies
// it to pass it on; the copy the match reads is a usize register, set by
// a cast of the reference or 0, its tag a test of it against 0, and the
// match's comparison of that tag with 1 the test itself. The slot passed
// to the call keeps its memory, its word stored from the register.
struct Node { v: i64, next: ?&<u16> Node }

#[recursive(max_depth = 8)]
fn chain(c: ?&Node, p: i64) -> i64 {
    match c {
        Some(n) => (n.v ^ p) +% chain(n.next, p),
        None => 0,
    }
}

fn main() -> u8 {
    var pool: [Node; >..] = []
    pool.push(Node { v: 5, next: None })
    pool.push(Node { v: 7, next: None })
    chain(Some(&pool[0]), 3) as u8
}
