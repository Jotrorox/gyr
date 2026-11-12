// mote: check
// doc.pdf's tree in a Pool(T, N, gen) (docs/bytes.md §5.2): the same
// struct, static and insert, with the flag. The links are written as for
// a plain pool and carry a generation; a freed slot's link reads as None
// through the ? form.
struct Node { key: i16, left: ?&<u8 in pool> Node, right: ?&<u8 in pool> Node }   // 6 bytes, links included
static pool: Pool(Node, 64, gen) = Pool.new()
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

fn drop_left() {
    if let Some(l) = pool[1].left { pool.free(l) }
}
