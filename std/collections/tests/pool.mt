// The built-in Pool under `mote test` (docs/tools.md §2, docs/bytes.md
// §5.1, §5.2): doc.pdf puts it in std.collections. A plain Pool(T, N)
// numbers its slots from 1 and links name them; a Pool(T, N, gen) also
// frees them, and a link to a freed slot is stale: the ? form (an
// Option of a link: `if let Some`, `is_some`) reads it as None, also once
// its slot holds something new, while the link to the new occupant works.
// The trapping form is test/testing/pools.mt's.
struct Node { key: i16, left: ?&<u8 in tree> Node, right: ?&<u8 in tree> Node }
static tree: Pool(Node, 4, gen) = Pool.new()

struct Item { v: u8, next: ?&<u8 in items> Item }
static items: Pool(Item, 4) = Pool.new()

// One push for every test (each push is code of its own).
fn put(key: i16) -> &<u8 in tree> Node { tree.push(Node { key: key }) }

fn insert(key: i16) {
    if tree.len == 0 {
        put(key)
        return
    }
    var cur = &mut tree[1]
    loop {
        if key == cur.key { return }
        let next = if key < cur.key { cur.left } else { cur.right }
        if let Some(n) = next { cur = n; continue }
        let slot = put(key)
        if key < cur.key { cur.left = Some(slot) } else { cur.right = Some(slot) }
        return
    }
}

#[test]
fn plain_pool_links() {
    let a = items.push(Item { v: 1 })
    let b = items.push(Item { v: 2 })
    items[a].next = Some(b)
    assert(items.len == 2)
    assert(items[1].v == 1 && items[2].v == 2)
    if let Some(n) = items[a].next { assert(n.v == 2) } else { assert(false) }
}

#[test]
fn freed_child_reads_none() {
    insert(50)
    insert(30)
    insert(70)
    assert(tree[1].left.is_some())
    if let Some(l) = tree[1].left { tree.free(l) }
    assert(tree[1].left.is_none())
    assert(tree[1].right.is_some())
    assert(tree.len == 3)
}

#[test]
fn reused_slot_keeps_old_link_stale() {
    insert(50)
    insert(30)
    insert(70)
    let old = tree[1].left
    if let Some(l) = old { tree.free(l) }
    insert(40)   // slot 4: there is room to append
    insert(60)   // the pool is full: push reuses slot 2
    assert(old.is_none())
    if let Some(r) = tree[1].right {
        if let Some(l) = r.left { assert(l.key == 60) } else { assert(false) }
    } else {
        assert(false)
    }
    if let Some(l) = tree[1].left { assert(l.key == 40) } else { assert(false) }
}

#[test]
fn freed_slots_are_reused_first_free_first() {
    let a = put(1)
    let b = put(2)
    let c = put(3)
    let d = put(4)
    tree.free(c)
    tree.free(a)
    let e = Some(put(5))
    assert(tree[1].key == 5 && tree[b].key == 2 && tree[d].key == 4)
    let f = Some(put(6))
    assert(tree[3].key == 6)
    assert(e.is_some() && f.is_some() && tree.len == 4)
}

#[test]
fn a_link_survives_127_reuses() {
    let first = Some(put(0))
    put(1)
    put(2)
    put(3)   // full: from now on push reuses the one free slot
    if let Some(l) = first { tree.free(l) }
    var k: i16 = 1
    while k < 128 {   // slot 1 reused 127 times, freed after each
        let l = put(k)
        assert(first.is_none())
        tree.free(l)
        k = k + 1
    }
    let back = put(128)   // the 128th reuse: generation 2 * 128 + 1, which wraps to 1
    assert(first.is_some())
    assert(tree[back].key == 128)
}
