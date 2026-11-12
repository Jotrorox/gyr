// mote: check
// A link into a plain pool and one into a generational pool are different
// types (docs/bytes.md §5.2): the second carries a generation the first
// has not, and each names its own static.
struct Node { key: i16, next: ?&<u8 in tree> Node }
static tree: Pool(Node, 8, gen) = Pool.new()
static spare: Pool(Node, 8) = Pool.new()

fn main() {
    let a = tree.push(Node { key: 1 })
    let b = spare.push(Node { key: 2 })
    // error@+1: expected &<u8 in tree> Node, found &<u8 in spare> Node
    tree[a].next = Some(b)
}
