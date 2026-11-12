// mote: check
// The ? form of a generational link is an Option: it is None when the link
// is stale (docs/bytes.md §5.2), so it is not a link until that is handled.
struct Node { key: i16, next: ?&<u8 in tree> Node }
static tree: Pool(Node, 8, gen) = Pool.new()

fn next_key(n: &<u8 in tree> Node) -> i16 {
    // error@+1: expected &<u8 in tree> Node, found Option<&<u8 in tree> Node>
    let m: &<u8 in tree> Node = tree[n].next
    tree[m].key
}
