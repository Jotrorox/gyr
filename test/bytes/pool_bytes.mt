// mote: size --sim --target attiny85
// doc.pdf's tree (pool.mt) through its byte image (docs/bytes.md §2,
// §5.1): "a single eeprom.write(pool.to_bytes()) persists it; from_bytes
// verifies every tag, length and link before the bytes become a value".
// The pool has 8 slots here, so that it, its image and the value
// from_bytes makes fit the ATtiny85's RAM together; Node and insert are
// doc.pdf's. The copy has the same bytes and walks to the same keys; and
// from_bytes refuses a length above the slots (Length), a link above the
// length (Link), and a 0 in a pool link without ? (Null).
// pool_bytes.run.sim expects every check to pass.
use std.bytes

struct Node { key: i16, left: ?&<u8 in pool> Node, right: ?&<u8 in pool> Node }   // 4 bytes, links included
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

// A ring of cells in a pool, whose links may not be null.
struct Cell { v: u8, next: &<u8 in cells> Cell }
static cells: Pool(Cell, 4) = Pool.new()

const KEYS: [i16; 6] = [40, 20, 60, 10, 30, 50]

static var checks: u8 = 0
static var fails: u8 = 0

fn check(ok: bool) {
    checks = checks +% 1
    if !ok { fails = fails +% 1 }
}

// The keys of the tree in p, in order, summed with their positions, by
// the links read as slot numbers of p itself.
fn order(p: &Pool(Node, 8)) -> i16 {
    var stack: [u8; ..8] = []
    var at: u8 = 1
    var sum: i16 = 0
    var k: i16 = 1
    loop {
        while at != 0 {
            stack.push(at)
            at = 0
            if let Some(l) = p[stack[stack.len() - 1] as usize].left { at = slot_of(l) }
        }
        match stack.pop() {
            Some(s) => {
                sum = sum + k * p[s as usize].key
                k = k + 1
                if let Some(r) = p[s as usize].right { at = slot_of(r) }
            }
            None => return sum,
        }
    }
}

// A link's slot number, through the slot it names in pool.
fn slot_of(l: &<u8 in pool> Node) -> u8 {
    for i in 1..pool.len + 1 {
        if pool[i].key == pool[l].key { return i as u8 }
    }
    0
}

fn main() {
    for k in KEYS { insert(k) }
    check(pool.len == 6)
    let b = pool.to_bytes()
    check(b.len() == 8 * 4 + 1 && b[32] == 6)
    match bytes.from_bytes<Pool(Node, 8)>(&b) {
        Ok(q) => {
            check(q.len == 6)
            let c = q.to_bytes()
            var same = true
            for i in 0..33 { if c[i] != b[i] { same = false } }
            check(same)
            check(order(&q) == order(&pool))
            check(order(&q) == 1 * 10 + 2 * 20 + 3 * 30 + 4 * 40 + 5 * 50 + 6 * 60)
        }
        Err(_) => check(false),
    }
    var bad = b
    bad[32] = 9                              // a length above the 8 slots
    if let Err(e) = bytes.from_bytes<Pool(Node, 8)>(&bad) { check(e == bytes.Error.Length) } else { check(false) }
    bad = b
    bad[2] = 7                               // slot 1's left link: slot 7, above the length 6
    if let Err(e) = bytes.from_bytes<Pool(Node, 8)>(&bad) { check(e == bytes.Error.Link) } else { check(false) }
    bad = b
    bad[32] = 1                              // only the root in use: its links point past it
    if let Err(e) = bytes.from_bytes<Pool(Node, 8)>(&bad) { check(e == bytes.Error.Link) } else { check(false) }
    var ring: [u8; 9] = [1, 2, 2, 1, 0, 0, 0, 0, 2]   // two cells linked to each other
    check(bytes.from_bytes<Pool(Cell, 4)>(&ring).is_ok())
    ring[3] = 0                              // cell 2's link: 0, which &<u8 in cells> may not be
    if let Err(e) = bytes.from_bytes<Pool(Cell, 4)>(&ring) { check(e == bytes.Error.Null) } else { check(false) }
}
