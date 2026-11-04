// mote: ir
// pass inline's clean-up (docs/passes.md §9): the index of `for x in T`
// (8 elements) and the counter of `for i in 0..200` become u8 (the index
// gets a cast for its elem), `for i in 0..300` stays usize (it would
// pass 255); the string's slice has constant bounds, so its len is 3 and
// its elem reads the flash array; push's unused Option<()> result slot is
// written only, so its writes and the slot go; @acc's address is
// computed once per block.
const T: [u8; 8] = [1, 2, 3, 4, 5, 6, 7, 8]

static var acc: u8 = 0
static var buf: [u8; ..4] = []

fn main() {
    for x in T { acc = acc +% x }
    for i in 0..200 { acc = acc +% 1 }
    for i in 0..300 { acc = acc +% 2 }
    for c in "abc" { acc = acc ^ c }
    buf.push(acc)
}
