// lru: an LRU cache of capacity N/8 under N skewed lookups, with an
// invalidation every 16th operation: a hash map (open addressing, linear
// probing, backward-shift deletion) from key to node, and a doubly linked
// recency list with two sentinels; a miss on a full cache evicts the least
// recently used entry. Prints hits, misses, removes, the final count, a hash
// of the keys in recency order and the sum of the values. A port of Goose's
// bench/goose/lru.goose at commit 1838de45.
//
// Representation: Goose keeps the nodes in its stdlib slot_pool (a grow-only
// array plus a LIFO freelist of slot indices) and links them with 4-byte
// pool-relative references (`Node&<u32 in pool.items>?`), in the nodes and in
// the map's slots. Mote's Pool(T, N) holds at most 65535 slots and its relative
// links are self-relative `&<u8>`/`&<u16>` only, so the pool here is the same
// thing written out: a growing array `items` with a grow-shrink freelist
// `free` of u32 slot indices (alloc pops the freelist or pushes, free pushes the
// index, LIFO as slot_pool), and every link is a u32 index into `items`, NIL
// (0xFFFFFFFF) for Goose's null. Node and Slot keep Goose's sizes (16 and 8
// bytes). Goose's global pool and slots are locals of main passed by
// reference (a growing array cannot be a static); the mask stays a static.
use os.stdio
use std.fmt

const N: u32 = 32000000 // BENCH_N
const CAP: u32 = N / 8
const KEYS: u32 = CAP * 2
const NIL: u32 = 0xFFFFFFFF

struct Node { key: i32, val: i32, prev: u32, next: u32 }

// node == NIL: empty.
struct Slot { key: i32, node: u32 }

static var mask: u64 = 0

fn xs_next(x: u64) -> u64 {
    var v = x
    v ^= v << 13
    v ^= v >> 7
    v ^= v << 17
    v
}

fn xs_mod(x: u64, k: u64) -> i64 { (x % k) as i64 }

fn print_i64(v: i64) {
    var b: [u8; 32] = [0; 32]
    let n = fmt.write(&mut b, "{}\n", v).unwrap()
    stdio.out(&b[0..n])
}

fn print_u64(v: u64) {
    var b: [u8; 32] = [0; 32]
    let n = fmt.write(&mut b, "{}\n", v).unwrap()
    stdio.out(&b[0..n])
}

fn next_pow2(x: u64) -> u64 {
    var p: u64 = 1
    while p < x { p = p << 1 }
    p
}

// --- the pool: slot_pool's alloc_index and free -------------------------------

fn alloc_index(items: &mut [Node; >..], free: &mut [u32; >..<], value: Node) -> u32 {
    if free.len() != 0 {
        let i = free.pop().unwrap()
        items[i] = value
        return i
    }
    let i = items.len() as u32
    items.push(value)
    i
}

fn free_index(items: &[Node; >..], free: &mut [u32; >..<], i: u32) {
    assert(i < items.len() as u32)
    free.push(i)
}

// --- the map --------------------------------------------------------------------

fn home(key: i64) -> u64 { ((key as u64 *% 0x9E3779B97F4A7C15) >> 24) & mask }

// The slot holding `key`, or the empty slot where it would go.
fn find(slots: &[Slot; >..], key: i64) -> u64 {
    var i = home(key)
    loop {
        let s = slots[i]
        if s.node == NIL || s.key as i64 == key { break }
        i = (i + 1) & mask
    }
    i
}

// Backward-shift deletion: slide later entries of the probe run down over the
// hole, so no tombstones accumulate.
fn map_remove(slots: &mut [Slot; >..], at: u64) {
    var i = at
    var j = i
    loop {
        j = (j + 1) & mask
        let s = slots[j]
        if s.node == NIL { break }
        let h = home(s.key as i64)
        if (i < j && (h <= i || h > j)) || (i > j && h <= i && h > j) {
            slots[i] = s
            i = j
        }
    }
    slots[i].node = NIL
}

// --- the list -------------------------------------------------------------------

fn unlink(items: &mut [Node; >..], n: u32) {
    let p = items[n].prev
    let q = items[n].next
    assert(p != NIL)
    assert(q != NIL)
    items[p].next = q
    items[q].prev = p
}

fn link_front(items: &mut [Node; >..], head: u32, n: u32) {
    let q = items[head].next
    assert(q != NIL)
    items[n].prev = head
    items[n].next = q
    items[q].prev = n
    items[head].next = n
}

fn main() {
    var nslots = next_pow2(CAP as u64 * 2)
    if nslots < 16 { nslots = 16 }
    mask = nslots - 1
    var slots: [Slot; >..] = []
    for i in 0..nslots { slots.push(Slot { key: 0, node: NIL }) }
    var items: [Node; >..] = []
    var free: [u32; >..<] = []
    // Two sentinels: the list is never empty, so no link is NIL in practice.
    let hi = alloc_index(&mut items, &mut free, Node { key: -1, val: 0, prev: NIL, next: NIL })
    let ti = alloc_index(&mut items, &mut free, Node { key: -1, val: 0, prev: NIL, next: NIL })
    items[hi].next = ti
    items[ti].prev = hi
    var count: u32 = 0
    var hits: i64 = 0
    var misses: i64 = 0
    var removes: i64 = 0
    var r: u64 = 12345
    for op in 0..N {
        r = xs_next(r)
        let a = xs_mod(r, KEYS as u64)
        let key = (a * a) / KEYS as i64 // Skewed towards small keys.
        let at = find(&slots, key)
        let f = slots[at].node
        if xs_mod(r >> 40, 16) == 0 {
            // An invalidation: drop the entry if it is cached.
            if f != NIL {
                unlink(&mut items, f)
                map_remove(&mut slots, at)
                free_index(&items, &mut free, f)
                count -= 1
                removes += 1
            }
            continue
        }
        if f != NIL {
            items[f].val += 1
            unlink(&mut items, f)
            link_front(&mut items, hi, f)
            hits += 1
            continue
        }
        misses += 1
        var ins = at
        if count == CAP {
            let lru = items[ti].prev
            assert(lru != NIL)
            unlink(&mut items, lru)
            let lat = find(&slots, items[lru].key as i64)
            map_remove(&mut slots, lat)
            free_index(&items, &mut free, lru)
            count -= 1
            // The deletion may have shifted entries in this key's probe run,
            // so the empty slot found above can be stale.
            ins = find(&slots, key)
        }
        let ni = alloc_index(&mut items, &mut free, Node { key: key as i32, val: (key % 1000) as i32, prev: NIL, next: NIL })
        slots[ins] = Slot { key: key as i32, node: ni }
        link_front(&mut items, hi, ni)
        count += 1
    }
    // Walk the list from most to least recent, so the order is checked too.
    var walk: u64 = 0
    var vals: i64 = 0
    var cur = items[hi].next
    loop {
        if cur == NIL { break }
        if items[cur].key < 0 { break }
        walk = walk *% 31 +% items[cur].key as u64
        vals += items[cur].val as i64
        cur = items[cur].next
    }
    print_i64(hits)
    print_i64(misses)
    print_i64(removes)
    print_i64(count as i64)
    print_u64(walk)
    print_i64(vals)
}
