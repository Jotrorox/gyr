// mote: check
// A link is not invalidated by free: a stale link reads a valid value of
// the right type, never freed memory.
struct Node { key: i16, next: ?&<u8 in pool> Node }

fn Pool(T: type, N: usize) -> type { [T; ..N] }  // until std.collections exists
static var pool: Pool(Node, 8) = Pool.new()
static var HEAD: ?&<u8 in pool> Node = None

fn main() {
    let l: &<u8 in pool> Node = pool.push(Node { key: 1 })
    HEAD = Some(l)
    pool.free(l)
    pool.free(l)
}
