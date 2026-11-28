// mote: ir --verify --host linux-aarch64
// extend on a host (docs/stacks.md §8.1): the top past all the elements,
// stored first, then the bytes copied upward, 8 at a time while more than
// 8 are left, then the last 8, under 8 the first and last 4, 2 or 1 (a
// load and a store of an integer through an address cast from usize), then
// the length. A literal's count is known: its words unrolled, no branch.
// A max is one compare for all of them.
fn add(to: &mut [u8; >..], s: &[u8]) { to.extend(s) }

fn main() -> u8 {
    var a: [u8; >..] = []
    a.extend(b"0123456789")
    var b: [u16; >..] = [] max = 4
    b.extend(&[1, 2, 3])
    var c: [u8; >..] = []
    add(&mut c, &a[2..9])
    c[0]
}
