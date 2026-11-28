// mote: check
// opt = "speed" on an AArch64 host, round 3 (docs/host.md §17): addresses
// as chains, a link's test as cbz, two casts as one extension, a byval
// argument loaded from its slot, a spilled value's store read back. Each
// test computes through one of them and asserts the result; the inputs
// come from statics, so that no constant folds them away.
static var R1: u32 = 1
static var ZERO: f32 = 0.0
static var RSEED: u64 = 12345
static var RH: [u16; 6] = [0, 3, 0xFFFE, 0x8000, 0x7FFF, 1]

struct V3 { x: f32, y: f32, z: f32 }

struct Xf { m: [f32; 9], t: V3 }

// 120 bytes: an element (2^s + 1) 2^t bytes is not, so its index multiplies
struct Big { id: i32, local: Xf, world: Xf, kids: [u32; ..4] }

struct Part { pos: V3, vel: V3 }

fn ident() -> Xf { Xf { m: [1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0], t: V3 { x: 0.0, y: 0.0, z: 0.0 } } }

// a field of a field of an element at a register index, in a capacity
// array: one madd and the access at the summed offset
fn moved(bs: &mut [Big; >..], step: f32) -> u32 {
    var n: u32 = 0
    for i in 0..bs.len() {
        if bs[i].id % 3 == 0 {
            bs[i].local.t.x = step
            bs[i].local.t.z = step + 1.0
            n += 1
        }
    }
    n
}

// a field read by three accesses, each through a field of it: the base's
// offsets, the field itself gone
fn stepped(ps: &mut [Part; >..]) -> i64 {
    for i in 0..ps.len() {
        let p = &mut ps[i]
        p.vel.y = p.vel.y - 0.5
        p.pos.x = p.pos.x + p.vel.x
        p.pos.y = p.pos.y + p.vel.y
        p.pos.z = p.pos.z + p.vel.z
    }
    var t: i64 = 0
    for p in ps { t += (p.pos.x * 4.0) as i64 + (p.pos.y * 4.0) as i64 + (p.pos.z * 4.0) as i64 }
    t
}

struct Node { key: i32, val: i32, prev: u32, next: u32 }

// an element's field read and written (an address read twice): its whole
// address at once
fn bumped(items: &mut [Node; >..], at: u32) -> i32 {
    items[at].val += 1
    items[at].prev = items[at].next +% 1
    items[at].val + items[at].prev as i32
}

#[test]
fn address_chains() {
    var bs: [Big; >..] = []
    for k in 0..(R1 * 30) { bs.push(Big { id: k as i32, local: ident(), world: ident(), kids: [] }) }
    assert(moved(&mut bs, 2.0) == 10)
    var sum: f32 = 0.0
    for b in &bs { sum = sum + b.local.t.x + b.local.t.z + b.world.m[4] }
    assert(sum == 80.0)
    var ps: [Part; >..] = []
    for k in 0..(R1 * 8) {
        let f = k as f32
        ps.push(Part { pos: V3 { x: f, y: 10.0, z: ZERO - f }, vel: V3 { x: 1.0, y: 0.0, z: 0.25 } })
    }
    assert(stepped(&mut ps) == 344)
    var items: [Node; >..] = []
    for k in 0..(R1 * 4) { items.push(Node { key: k as i32, val: 10, prev: 0, next: k * 5 }) }
    assert(bumped(&mut items, R1 * 2) == 22)
    assert(items[2].val == 11 && items[2].prev == 11 && items[1].val == 10)
}

struct Cell { v: i32, next: ?&Cell }

// a link's test in a loop and a match: cbz or cbnz on the link
fn walk(c: ?&Cell) -> i32 {
    var t: i32 = 0
    var at = c
    loop {
        match at {
            Some(n) => {
                t += n.v
                at = n.next
            }
            None => break,
        }
    }
    t
}

#[test]
fn link_branches() {
    let c3 = Cell { v: 7, next: None }
    let c2 = Cell { v: R1 as i32 * 5, next: Some(&c3) }
    let c1 = Cell { v: 2, next: Some(&c2) }
    assert(walk(Some(&c1)) == 14)
    assert(walk(None) == 0)
}

// a u16 seen as i16, then as a 64-bit index offset: sxth once
fn widened(k: usize) -> i64 {
    let h = RH[k] as i16
    let w = h as i64
    w * 3
}

#[test]
fn narrow_casts() {
    assert(widened(R1 as usize) == 9)
    assert(widened(R1 as usize * 2) == -6)
    assert(widened(R1 as usize * 3) == -98304)
    assert(widened(R1 as usize * 4) == 98301)
}

// an Option<&Cell> passed by value down a recursion: its word loaded from
// the caller's slot into x0
#[recursive(max_depth = 16)]
fn chain_sum(c: ?&Cell, p: i32) -> i32 {
    match c {
        Some(n) => n.v * p + chain_sum(n.next, p),
        None => 0,
    }
}

#[test]
fn byval_slots() {
    let c3 = Cell { v: 7, next: None }
    let c2 = Cell { v: 5, next: Some(&c3) }
    let c1 = Cell { v: R1 as i32 * 2, next: Some(&c2) }
    assert(chain_sum(Some(&c1), 3) == 42)
}

fn xs(x: u64) -> u64 {
    var v = x
    v ^= v << 13
    v ^= v >> 7
    v ^= v << 17
    v
}

fn probe(t: &[u32; >..], k: u64) -> u64 { (k % t.len() as u64) +% t[(k % 7) as usize] as u64 }

// more values live across the loop's calls than callee-saved registers:
// some spilled, each store read back right after
fn busy(t: &[u32; >..], n: u32) -> u64 {
    var a: u64 = 1
    var b: u64 = 2
    var c: u64 = 3
    var d: u64 = 4
    var e: u64 = 5
    var f: u64 = 6
    var g: u64 = 7
    var h: u64 = 8
    var i2: u64 = 9
    var j: u64 = 10
    var k: u64 = 11
    var l: u64 = 12
    var r = RSEED
    for i in 0..n {
        r = xs(r)
        let q = probe(t, r)
        a = a +% q
        b = b ^ (q >> 1)
        c = c +% (q & 7)
        d = d +% a
        e = e ^ b
        f = f +% c
        g = g +% (i as u64)
        h = h +% probe(t, q)
        i2 = i2 ^ h
        j = j +% e
        k = k +% (f >> 2)
        l = l +% g
    }
    a +% b +% c +% d +% e +% f +% g +% h +% i2 +% j +% k +% l
}

fn busy_ref(t: &[u32; >..], n: u32) -> u64 {
    var v: [u64; 12] = [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12]
    var r = RSEED
    for i in 0..n {
        r = xs(r)
        let q = probe(t, r)
        v[0] = v[0] +% q
        v[1] = v[1] ^ (q >> 1)
        v[2] = v[2] +% (q & 7)
        v[3] = v[3] +% v[0]
        v[4] = v[4] ^ v[1]
        v[5] = v[5] +% v[2]
        v[6] = v[6] +% (i as u64)
        v[7] = v[7] +% probe(t, q)
        v[8] = v[8] ^ v[7]
        v[9] = v[9] +% v[4]
        v[10] = v[10] +% (v[5] >> 2)
        v[11] = v[11] +% v[6]
    }
    var s: u64 = 0
    for x in v { s = s +% x }
    s
}

#[test]
fn stored_reloads() {
    var t: [u32; >..] = []
    for k in 0..(R1 * 9) { t.push(k * 17 + 3) }
    assert(busy(&t, R1 * 1000) == busy_ref(&t, R1 * 1000))
}

static var F2: f64 = 2.0
static var FX: [f64; 4] = [1.5, 0.0, 1.0, 3.25]
static var GX: [f32; 3] = [0.75, 0.0, 300000000000000000000000000000000000000.0]

// 2.0 times x as x + x: the same bits, a zero's sign and an overflow too
fn doubled(x: f64) -> f64 {
    let two: f64 = 2.0
    two * x
}

fn doubled32(x: f32) -> f32 { x * 2.0 }

// a loop's comparison with a constant no immediate form fits (20000)
fn orbit(cx: f64, cy: f64) -> i64 {
    let two: f64 = 2.0
    let four: f64 = 4.0
    var x: f64 = 0.0
    var y: f64 = 0.0
    var i: i64 = 0
    while i < 20000 && x * x + y * y <= four {
        let nx = x * x - y * y + cx
        y = two * x * y + cy
        x = nx
        i += 1
    }
    i
}

#[test]
fn float_twice() {
    assert(doubled(FX[0]) == 3.0)
    let nz = FX[1] * (FX[1] - FX[3])
    assert(doubled(nz) == 0.0 && F2 / doubled(nz) < 0.0)
    var big = FX[0]
    for _ in 0..1023 { big = big * F2 }
    assert(doubled(big) == F2 * big && doubled(big) > big)
    assert(doubled(FX[1] - FX[3]) == FX[1] - 6.5)
    assert(doubled32(GX[0]) == 1.5)
    let nz32 = GX[1] * (ZERO - GX[0])
    assert(GX[0] / doubled32(nz32) < 0.0)
    assert(doubled32(GX[2]) == doubled32(GX[2]) && doubled32(GX[2]) > GX[2])
    assert(orbit(FX[1], FX[1]) == 20000)
    assert(orbit(FX[0], FX[1]) == 2)
}

struct D3 { a: f64, b: f64, c: f64 }

// two floats one access apart through one base: one ldp of d (the later
// load moved up over a store to other bytes)
fn spread(ds: &mut [D3; >..]) -> f64 {
    var t: f64 = 0.0
    for i in 0..ds.len() {
        let d = &mut ds[i]
        d.c = d.a + d.b
        t = t + d.c * d.a
    }
    t
}

#[test]
fn float_pairs() {
    var ds: [D3; >..] = []
    for k in 0..(R1 * 6) {
        let f = k as f64
        ds.push(D3 { a: f, b: f + FX[0], c: FX[1] })
    }
    assert(spread(&mut ds) == 132.5)
    assert(ds[5].c == 11.5)
}

static var MV: [i64; 4] = [987654321, 7, 13, 1000003]
static var MW: [u32; 3] = [4000000000, 77, 3]

// a multiply read once by the add or sub after it: madd, msub (a
// remainder by a constant, its quotient times the divisor taken away)
fn digits(v: i64) -> i64 {
    var d = v
    var s: i64 = 0
    while d > 0 {
        s = s * 7 + d % 10
        d /= 10
    }
    s
}

fn fused(a: i64, b: i64, c: i64) -> i64 { c - a * b + (a * b + c) * 3 }

fn fused32(a: u32, b: u32, c: u32) -> u32 { c -% a *% b +% (a *% b +% c) }

#[test]
fn multiply_adds() {
    assert(digits(MV[0]) == 7846533)
    assert(fused(MV[1], MV[2], MV[3]) == 4000194)
    assert(fused32(MW[0], MW[1], MW[2]) == 6)
}

const NONE: u32 = 0xFFFFFFFF

struct Kid2 { l: u32, r: u32 }

// a leaf pushed with NONE in both links: one mov of the constant, the two
// stores one stp
#[recursive(max_depth = 24)]
fn grow_kids(pool: &mut [Kid2; >..], depth: u32) -> u32 {
    if depth == 0 {
        pool.push(Kid2 { l: NONE, r: NONE })
        return (pool.len() - 1) as u32
    }
    let l = grow_kids(pool, depth - 1)
    let r = grow_kids(pool, depth - 1)
    pool.push(Kid2 { l: l, r: r })
    (pool.len() - 1) as u32
}

#[test]
fn constants_made_once() {
    var pool: [Kid2; >..] = []
    let root = grow_kids(&mut pool, R1 * 4)
    assert(root == 30 && pool.len() == 31)
    assert(pool[0].l == NONE && pool[0].r == NONE && pool[2].l == 0 && pool[2].r == 1)
}
