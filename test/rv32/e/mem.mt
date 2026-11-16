// mote: build --sim --asm
// test/thumb/sel/mem.mt for the RV32 backend (docs/rv32.md §6, §13), on this
// directory's test part (mote.toml); mem.run.sim expects every check to pass.
// What it exercises, as written for the Thumb backend:
// Memory (docs/thumb.md §6.2): folded field and element addresses, slices
// of words, a [u16; ..N], u64 elements, the fields of a wire struct at
// odd offsets (byte by byte: ARMv6-M has no unaligned access), copies
// inline and by __memcpy, fills unrolled and by __fill (a scalar element
// through the call temporaries, a struct element by its address), the
// null niche of Option<&T>, and a flash table. mem.run.sim expects every
// check to pass.
static var k: usize = 1
static var seed: u32 = 7

static var checks: u8 = 0
static var fails: u8 = 0

fn check(ok: bool) {
    checks = checks +% 1
    if !ok { fails = fails +% 1 }
}

struct Pkt wire { tag: u8, len: u16, crc: u32, flags: u8 }
struct Pair { a: u32, b: u8 }
struct Big { words: [u32; 10] }

const TABLE: [u32; 4] = [0x11111111, 0x22222222, 0x33333333, 0x44444444]

fn sum(xs: &[u32]) -> u32 {
    var t: u32 = 0
    for x in xs { t = t +% x }
    t
}

fn wire(p: &mut Pkt, v: u32) -> u32 {
    p.crc = v
    p.len = 0x1234
    p.crc as u32 +% p.len as u32 +% p.tag as u32
}

fn copies(src: Big) -> u32 {
    var b = src
    b.words[9] = 5
    var q = Pair { a: 3, b: 4 }
    let r = q
    q.a = 9
    b.words[0] +% b.words[9] +% r.a +% q.a
}

fn fills(i: usize) -> u32 {
    var w: [u32; 20] = [seed; 20]
    var h: [u16; 6] = [7; 6]
    var p: [Pair; 3] = [Pair { a: 2, b: 1 }; 3]
    w[i] +% h[i] as u32 +% p[i].a +% w[19]
}

fn first(o: Option<&u32>) -> u32 {
    match o {
        Some(r) => r,
        None => 99,
    }
}

fn main() {
    var arr: [u32; 5] = [1, 2, 3, 4, 5]
    check(sum(&arr) == 15 && sum(&arr[k..4]) == 9)
    var d: [u64; 3] = [1, 0x100000000, 3]
    d[k] = d[k] +% 1
    check(d[1] == 0x100000001 && d[2] == 3)
    var q: [u16; ..5] = []
    q.push(10)
    q.push(20)
    check(q.len() == 2 && q[k] == 20)
    var p = Pkt { tag: 1, len: 0, crc: 0, flags: 2 }
    check(wire(&mut p, 0x01020304) == 0x01020304 + 0x1234 + 1 && p.flags == 2)
    let big = Big { words: [seed; 10] }
    check(copies(big) == 7 + 5 + 3 + 9)
    check(fills(k) == 7 + 7 + 2 + 7)
    check(first(Some(&arr[0])) == 1 && first(None) == 99)
    check(TABLE[k] == 0x22222222 && TABLE[k + 2] == 0x44444444)
}
