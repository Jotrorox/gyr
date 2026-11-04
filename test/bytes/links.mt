// mote: size --sim --target attiny85
// Round trips of two wire structs with relative links (docs/bytes.md §2,
// §5): a binary tree in one array, with links two bytes and one byte
// wide, forwards and backwards, null for none; and a ring whose links may
// not be null. The links are relative, so the bytes are the same wherever
// the structure is. And what from_bytes refuses: a link before the array,
// one past its end, one between two elements, and a null link where the
// type has no ?. links.run.sim expects every check to pass.
use std.bytes

static var checks: u8 = 0
static var fails: u8 = 0

fn check(ok: bool) {
    checks = checks +% 1
    if !ok { fails = fails +% 1 }
}

fn same(a: &[u8], b: &[u8]) -> bool {
    if a.len() != b.len() { return false }
    for i in 0..a.len() {
        if a[i] != b[i] { return false }
    }
    true
}

// A binary tree in one array: links from the field to a node of the
//    same array, two bytes wide and one byte wide, null for none.
struct Node wire { key: i16, left: ?&<u16> Node, right: ?&<u8> Node }
struct Tree wire { root: u8, nodes: [Node; 4] }

// A ring: every cell links to the next, and a link may not be null.
struct Cell wire { v: u8, next: &<u16> Cell }
struct Ring wire { cells: [Cell; 3] }

fn tree_sum(t: &Tree) -> i16 {
    var sum: i16 = 0
    var stack: [&Node; ..4] = []
    stack.push(&t.nodes[t.root as usize])
    while let Some(n) = stack.pop() {
        sum = sum + n.key
        if let Some(l) = n.left { stack.push(l) }
        if let Some(r) = n.right { stack.push(r) }
    }
    sum
}

fn ring_sum(r: &Ring) -> u16 {
    var sum: u16 = 0
    var c = &r.cells[0]
    for _ in 0..6 {
        sum = sum + c.v as u16
        c = c.next
    }
    sum
}

fn trees() {
    var t = Tree { root: 1, nodes: [Node { key: 0, left: None, right: None }; 4] }
    t.nodes[0].key = 10
    t.nodes[1].key = 20
    t.nodes[2].key = 30
    t.nodes[3].key = 40
    t.nodes[1].left = Some(&t.nodes[0])      // a link backwards
    t.nodes[1].right = Some(&t.nodes[3])     // a one-byte link forwards
    t.nodes[3].left = Some(&t.nodes[2])
    check(tree_sum(&t) == 100)
    let b = t.to_bytes()
    check(b.len() == 1 + 4 * 5)
    match bytes.from_bytes<Tree>(&b) {
        Ok(u) => {
            check(tree_sum(&u) == 100)
            check(same(&u.to_bytes(), &b))   // the links are relative: the same bytes anywhere
        }
        Err(_) => check(false),
    }
    // Node 1's left link (bytes 1 + 5 + 2, 3) is -5: node 0. Point it before the array.
    var bad = b
    bad[8] = 0xf0
    bad[9] = 0xff
    if let Err(e) = bytes.from_bytes<Tree>(&bad) { check(e == bytes.Error.Link) } else { check(false) }
    // Node 1's right link (byte 1 + 5 + 4) is 13: node 3. Make it land inside node 3.
    bad = b
    bad[10] = 14
    if let Err(e) = bytes.from_bytes<Tree>(&bad) { check(e == bytes.Error.Link) } else { check(false) }
    // A one-byte link past the array's end.
    bad = b
    bad[10] = 0x7f
    if let Err(e) = bytes.from_bytes<Tree>(&bad) { check(e == bytes.Error.Link) } else { check(false) }
}

fn rings() {
    var r: Ring = undefined
    for i in 0..3 {
        r.cells[i].v = (i + 1) as u8
        r.cells[i].next = &r.cells[(i + 1) % 3]
    }
    check(ring_sum(&r) == 12)
    let b = r.to_bytes()
    match bytes.from_bytes<Ring>(&b) {
        Ok(q) => check(ring_sum(&q) == 12),
        Err(_) => check(false),
    }
    var bad = b
    bad[4] = 0                               // cell 1's link: null, which &<u16> Cell may not be
    bad[5] = 0
    if let Err(e) = bytes.from_bytes<Ring>(&bad) { check(e == bytes.Error.Null) } else { check(false) }
}

fn main() {
    trees()
    rings()
}
