// mote: size --sim --target attiny85
// doc.pdf's binary tree in a Pool ("Memory model"), with struct Node, the
// static and insert copied verbatim (docs/bytes.md §5.1): Node is 4 bytes,
// links included, wire layout by construction, and the pool's image is its
// 64 slots and the length, 257 bytes. pool.run.sim inserts eight keys
// (one twice) and checks the tree it built: `len` 7, the keys in order by
// walking the links (cur = n through each pool link), and the depth of
// the leftmost key. The round trip through to_bytes and from_bytes is
// pool_bytes.mt: two images of this pool do not fit the ATtiny85's RAM.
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

const KEYS: [i16; 8] = [50, 30, 70, 20, 40, 30, 60, -5]

static var len: u8 = 0
static var keys: [i16; ..8] = []   // in order, from the links
static var leftmost: u8 = 0        // how many left links down from the root

// In order, with a stack of the links still to visit.
fn walk() {
    var stack: [&Node; ..8] = []
    var cur: ?&Node = Some(&pool[1])
    loop {
        while let Some(n) = cur {
            stack.push(n)
            cur = None
            if let Some(l) = n.left { cur = Some(l) }
        }
        match stack.pop() {
            Some(n) => {
                keys.push(n.key)
                cur = None
                if let Some(r) = n.right { cur = Some(r) }
            }
            None => return,
        }
    }
}

fn main() {
    for k in KEYS { insert(k) }
    len = pool.len as u8
    walk()
    var n = &pool[1]
    while let Some(l) = n.left {
        n = l
        leftmost = leftmost + 1
    }
}
