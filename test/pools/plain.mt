// mote: size --sim --target attiny85
// What gen costs (docs/bytes.md §5.2), the plain half: doc.pdf's tree
// (test/bytes/pool.mt) in a Pool(Node, 8). gen.mt is the same program
// with Pool(Node, 8, gen); test/pools/size.sh holds the difference to
// exactly one generation byte per slot and one more byte per link, so
// 8 + 8 × 2 = 24 bytes of RAM, and prints the flash both take. With gen
// absent, nothing of it is here: the pool is 8 × 4 + 1 = 33 bytes, the
// links one byte, and no trap site is a stale one.
struct Node { key: i16, left: ?&<u8 in pool> Node, right: ?&<u8 in pool> Node }
static pool: Pool(Node, 8) = Pool.new()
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
