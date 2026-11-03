// mote: check
// The binary tree from the concept document: links between pool slots,
// a reference walking them.
struct Node { key: i16, left: ?&<u8 in pool> Node, right: ?&<u8 in pool> Node }

fn Pool(T: type, N: usize) -> type { [T; ..N] }  // until std.collections exists
static var pool: Pool(Node, 64) = Pool.new()

fn insert(key: i16) {
    if pool.len == 0 {
        pool.push(Node { key: key })
        return
    }
    var cur = &mut pool[1]
    loop {
        if key == cur.key { return }
        let next = if key < cur.key { cur.left } else { cur.right }
        if let Some(n) = next { cur = n; continue }
        let slot = pool.push(Node { key: key })
        if key < cur.key { cur.left = Some(slot) } else { cur.right = Some(slot) }
        return
    }
}

fn remove_all() { pool.clear() }
