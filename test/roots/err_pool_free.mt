// mote: check
// A reference into a pool slot may not be used after a free.
struct Node { key: i16, next: ?&<u8 in pool> Node }

fn Pool(T: type, N: usize) -> type { [T; ..N] }  // until std.collections exists
static var pool: Pool(Node, 8) = Pool.new()

fn main() -> i16 {
    let l: &<u8 in pool> Node = pool.push(Node { key: 1 })
    let r = &mut pool[1]
    pool.free(l)
    // error@+1: 'r' is used after static 'pool' was truncated on line 11
    r.key = 3
    0
}
