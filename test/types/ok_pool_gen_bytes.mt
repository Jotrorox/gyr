// mote: check
// A Pool(T, N, gen) has a byte image: its slots, its generations, its
// length (docs/bytes.md §2, §5.2); from_bytes verifies it, links and all.
use std.bytes

struct Node { key: i16, next: ?&<u8 in pool> Node }
static pool: Pool(Node, 4, gen) = Pool.new()

fn main() -> bool {
    pool.push(Node { key: 1 })
    let b: [u8; 4 * 4 + 4 + 1] = pool.to_bytes()
    match bytes.from_bytes<Pool(Node, 4, gen)>(&b) {
        Ok(q) => q.len == 1 && q[1].key == 1,
        Err(_) => false,
    }
}
