// mote: check
// The proven stacks need more than the region holds (docs/stacks.md §5):
// an error at [memory] data in mote.toml, naming each stack and its need.
fn main() {
    var a: [u16; >..] = []
    var b: [u16; >..] = []
    for i in 0..20 { a.push(i) }
    for i in 0..20 { b.push(i) }
    assert(a.len() == b.len())
}
