// mote: check
// A generational pool is indexed by a number or by a link with its
// generation, not by a plain pool's link (docs/bytes.md §5.2).
struct Node { key: i16 }
static tree: Pool(Node, 8, gen) = Pool.new()
static spare: Pool(Node, 8) = Pool.new()

fn main() -> i16 {
    let b = spare.push(Node { key: 2 })
    // error@+1: Pool(Node, 8, gen) is indexed by a link into a generational pool, and &<u8 in spare> Node is a link into a plain one
    tree[b].key
}
