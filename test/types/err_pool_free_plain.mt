// mote: check
// Only a Pool(T, N, gen) frees (docs/bytes.md §5.2): a plain pool's slot
// freed under a live link would read its next occupant, with nothing to
// tell.
struct Node { key: i16 }
static pool: Pool(Node, 8) = Pool.new()

fn main() {
    let a = pool.push(Node { key: 1 })
    // error@+1: free needs Pool(T, N, gen): Pool(Node, 8) is push-only, and a slot freed under a live link would read the next occupant
    pool.free(a)
}
