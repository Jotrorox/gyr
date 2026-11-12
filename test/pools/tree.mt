// mote: size --sim --target attiny85
// The tree test of Pool(T, N, gen) (docs/bytes.md §5.2): doc.pdf's binary
// tree in a four-slot generational pool. 50, 30 and 70 go in (slots 1, 2,
// 3); 30 is freed through the root's link to it, and the root's left link,
// still holding slot 2 of generation 1, reads as None through the ? form
// (`if let Some(l) = root.left`). 40 then goes in left of the root (slot
// 4: there was room to append), and 60 left of 70: the pool is full, so
// push reuses the free slot 2, now of generation 3. The old link, kept in
// OLD, still reads as None, while the new link to slot 2 reads 60, and
// the tree walks in order as 40 50 60 70. tree.run.sim checks it all.
struct Node { key: i16, left: ?&<u8 in pool> Node, right: ?&<u8 in pool> Node }   // 6 bytes: links carry a generation
static pool: Pool(Node, 4, gen) = Pool.new()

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

static var OLD: ?&<u8 in pool> Node = None
static var stale_left: u8 = 0   // 1: the root's left link read as None after the free
static var stale_old: u8 = 0    // 1: OLD still reads as None after its slot was reused
static var new_key: i16 = 0     // what the new link to the reused slot reads
static var keys: [i16; ..4] = []

fn walk() {
    var stack: [&Node; ..4] = []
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
    insert(50)
    insert(30)
    insert(70)
    OLD = pool[1].left
    if let Some(l) = pool[1].left { pool.free(l) }
    if let Some(_) = pool[1].left {} else { stale_left = 1 }
    insert(40)
    insert(60)
    if let Some(_) = OLD {} else { stale_old = 1 }
    if let Some(r) = pool[1].right {
        if let Some(l) = r.left { new_key = l.key }
    }
    walk()
}
