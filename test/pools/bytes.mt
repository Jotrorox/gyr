// mote: size --sim --target attiny85
// A Pool(T, N, gen) through its byte image (docs/bytes.md §2, §5.2): the
// N slots, the N generations, the length. A tree of 40, 20 and 60 with 20
// freed: the root's left link stays in the image as slot 2 of generation
// 1, while slot 2 is now of generation 2, so the image keeps the stale
// link stale. from_bytes gives a copy with the same bytes, in which the
// live link to 60 names 60. It refuses a length above the slots (Length),
// a link to a slot above the length or to slot 0, and a link of an even
// generation, which push never makes (Link), and a 0 in a generational
// link without ? (Null). bytes.run.sim expects every check to pass.
use std.bytes

struct Node { key: i16, left: ?&<u8 in pool> Node, right: ?&<u8 in pool> Node }   // 6 bytes
static pool: Pool(Node, 4, gen) = Pool.new()

// A ring of cells whose links may not be null.
struct Cell { v: u8, next: &<u8 in cells> Cell }
static cells: Pool(Cell, 4, gen) = Pool.new()

static var checks: u8 = 0
static var fails: u8 = 0

fn check(ok: bool) {
    checks = checks +% 1
    if !ok { fails = fails +% 1 }
}

fn main() {
    let root = pool.push(Node { key: 40 })
    let l = pool.push(Node { key: 20 })
    let r = pool.push(Node { key: 60 })
    pool[root].left = Some(l)
    pool[root].right = Some(r)
    pool.free(l)
    let b = pool.to_bytes()
    check(b.len() == 4 * 6 + 4 + 1 && b[28] == 3)
    check(b[2] == 2 && b[3] == 1 && b[24] == 1 && b[25] == 2 && b[26] == 1 && b[27] == 0)
    match bytes.from_bytes<Pool(Node, 4, gen)>(&b) {
        Ok(q) => {
            check(q.len == 3)
            let c = q.to_bytes()
            var same = true
            for i in 0..29 { if c[i] != b[i] { same = false } }
            check(same)
            check(q[r].key == 60 && q[1].key == 40)
        }
        Err(_) => check(false),
    }
    var bad = b
    bad[28] = 5                              // a length above the 4 slots
    if let Err(e) = bytes.from_bytes<Pool(Node, 4, gen)>(&bad) { check(e == bytes.Error.Length) } else { check(false) }
    bad = b
    bad[2] = 4                               // the root's left link: slot 4, above the length 3
    if let Err(e) = bytes.from_bytes<Pool(Node, 4, gen)>(&bad) { check(e == bytes.Error.Link) } else { check(false) }
    bad = b
    bad[3] = 2                               // ... of generation 2: a free slot's
    if let Err(e) = bytes.from_bytes<Pool(Node, 4, gen)>(&bad) { check(e == bytes.Error.Link) } else { check(false) }
    bad = b
    bad[2] = 0                               // ... slot 0 of generation 1: not None, not a slot
    if let Err(e) = bytes.from_bytes<Pool(Node, 4, gen)>(&bad) { check(e == bytes.Error.Link) } else { check(false) }
    // two cells linked to each other, both of generation 1
    var ring: [u8; 17] = [1, 2, 1, 2, 1, 1, 0, 0, 0, 0, 0, 0, 1, 1, 0, 0, 2]
    check(bytes.from_bytes<Pool(Cell, 4, gen)>(&ring).is_ok())
    ring[4] = 0
    ring[5] = 0                              // cell 2's link: 0, which &<u8 in cells> may not be
    if let Err(e) = bytes.from_bytes<Pool(Cell, 4, gen)>(&ring) { check(e == bytes.Error.Null) } else { check(false) }
    check(cells.len == 0)
}
