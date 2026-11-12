// mote: check --layout
// A plain and a generational pool of the same type side by side, and two
// generational ones (docs/bytes.md §5.2): each link names its pool, and
// the flag of the pool it names sizes it: `near` (into hot) is two bytes,
// slot and generation, `far` (into cold) one: Node is 2 + 2 + 1 bytes,
// 6 with the padding key's alignment asks for.
struct Node { key: i16, near: ?&<u8 in hot> Node, far: ?&<u8 in cold> Node }
static hot: Pool(Node, 8, gen) = Pool.new()
static warm: Pool(Node, 8, gen) = Pool.new()
static cold: Pool(Node, 8) = Pool.new()

fn main() -> i16 {
    let c = cold.push(Node { key: 1 })
    let h = hot.push(Node { key: 2 })
    let w = warm.push(Node { key: 3 })
    hot[h].near = Some(h)
    hot[h].far = Some(c)
    warm.free(w)
    hot[h].key + cold[c].key
}
