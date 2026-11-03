// mote: check
// A reference made from a link is rooted at the pool like any other.
struct Node { key: i16, next: ?&<u8 in pool> Node }

fn Pool(T: type, N: usize) -> type { [T; ..N] }  // until std.collections exists
static var pool: Pool(Node, 8) = Pool.new()

fn main() -> i16 {
    var cur = &mut pool[1]
    if let Some(n) = cur.next {
        cur = n
        pool.free(n)
        // error@+1: 'cur' is used after static 'pool' was truncated on line 12
        return cur.key
    }
    0
}
