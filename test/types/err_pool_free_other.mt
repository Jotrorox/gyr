// mote: check
// free takes a link into the pool it frees (docs/bytes.md §5.2): a slot
// number of another pool would free the wrong slot.
struct Node { key: i16 }
static a: Pool(Node, 4, gen) = Pool.new()
static b: Pool(Node, 4, gen) = Pool.new()

fn main() {
    let l = a.push(Node { key: 1 })
    // error@+1: free takes a link into the pool it frees, and &<u8 in a> Node is a link into 'a'
    b.free(l)
}
