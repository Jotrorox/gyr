// mote: build --asm --sim
// The per-push check is absent from the binary when growth is bounded
// (docs/stacks.md §4): no compare with a limit and no call of a trap stub
// anywhere in the listing. A push is the length, the element's address,
// the top stored past it (an offset into the region), the element and the
// new length; the end of main's scope stores the mark back.
fn main() {
    var xs: [u8; >..] = []
    for i in 0..4 { xs.push(i) }
}
