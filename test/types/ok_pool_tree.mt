// mote: check
// doc.pdf's tree, verbatim: Pool(T, N) is built in (docs/bytes.md §5.1).
// Pool.new() takes its type from the static; pool.len is the slots in use;
// pool[k] is slot k, counting from 1; push fills the next slot and gives
// the link to it, a &<u8 in pool> Node that names the static; a pool link
// reads as the reference to its slot (cur = n), and a static Pool's slots
// are written through it, as an Atomic's value is.
struct Node { key: i16, left: ?&<u8 in pool> Node, right: ?&<u8 in pool> Node }   // 4 bytes, links included
static pool: Pool(Node, 64) = Pool.new()
fn insert(key: i16) {
    if pool.len == 0 {
        pool.push(Node { key: key })
        return
    }
    var cur = &mut pool[1]                          // slot numbers start at 1
    loop {
        if key == cur.key { return }
        let next = if key < cur.key { cur.left } else { cur.right }
        if let Some(n) = next { cur = n; continue }
        let slot = pool.push(Node { key: key })     // returns a &<u8 in pool> Node
        if key < cur.key { cur.left = Some(slot) } else { cur.right = Some(slot) }
        return
    }
}
