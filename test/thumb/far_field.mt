// mote: size --sim --target rp2040
// Fields beyond a large array, in async code (docs/thumb.md §5): `out`
// comes first in Pipe, so every other field is at an offset no ARMv6-M
// load or store encodes (more than 124), and the address needs a
// register of its own. In a poll function the pointer to the pipe, the
// slice and the counters are spilled around the checks, so an access may
// find both scratch registers holding its base and its value: the address
// is then made in the load's destination, or in a borrowed register.
// (std.test.pipe's write met the assert "no scratch register" this way.)
// far_field.run.sim and far_field_v8m.run.sim check what was read and
// written.
static var checks: u8 = 0
static var fails: u8 = 0
static var seen: [u32; 10] = [0; 10]
static var tail: [u8; 16] = [0; 16]

fn check(ok: bool) {
    checks = checks +% 1
    if !ok { fails = fails +% 1 }
}

struct Pipe<n: usize> {
    out: [u8; n],
    input: &flash [u8],
    pos: usize,
    chunk: usize,
    sent: usize,
    writes: usize,
    reads: usize,
    wide: u64,
    half: u16,
    closed: bool,
}

const TEXT: [u8; 26] = "abcdefghijklmnopqrstuvwxyz"

async fn write<n: usize>(p: &mut Pipe<n>, data: &flash [u8]) -> Result<(), u8> {
    p.writes += 1
    var i: usize = 0
    while i < data.len() && p.sent + i < n {
        p.out[p.sent + i] = data[i]
        i += 1
    }
    p.sent += data.len()
    p.wide = p.wide * 3 + p.sent as u64
    p.half = p.half + data.len() as u16
    Ok(())
}

async fn read<n: usize>(p: &mut Pipe<n>, buf: &mut [u8]) -> Result<usize, u8> {
    p.reads += 1
    if p.pos == p.input.len() {
        p.closed = true
        return Ok(0)
    }
    var k: usize = 0
    while k < buf.len() && p.pos + k < p.input.len() && (p.chunk == 0 || k < p.chunk) {
        buf[k] = p.input[p.pos + k]
        k += 1
    }
    p.pos += k
    Ok(k)
}

async fn echo<n: usize>(p: &mut Pipe<n>, buf: &mut [u8]) -> usize {
    var total: usize = 0
    while let Ok(k) = await read(p, buf) {
        if k == 0 { break }
        total += k
        match await write(p, &TEXT[total - k..total]) {
            Ok(_) => {}
            Err(_) => break,
        }
    }
    total
}

// The peer sends TEXT, 7 bytes a read; each read is written back to a
// pipe whose `out` has 12 bytes left.
fn run<n: usize>(at: usize) {
    var p: Pipe<n> = Pipe {
        out: [0xee; n],
        input: &TEXT,
        pos: 0,
        chunk: 7,
        sent: n - 12,
        writes: 0,
        reads: 0,
        wide: 0x1_0000_0001,
        half: 65000,
        closed: false,
    }
    var buf: [u8; 16] = [0; 16]
    let total = echo(&mut p, &mut buf).block()
    // 26 bytes: reads of 7, 7, 7, 5 and the one that finds the end
    check(total == 26)
    check(p.reads == 5)
    check(p.writes == 4)
    check(p.pos == 26)
    check(p.sent == n + 14)
    check(p.closed)
    // the last read left "vwxyz" at the front of buf, "tu" of the one before behind it
    check(buf[0] == b'v' && buf[4] == b'z' && buf[5] == b't' && buf[6] == b'u' && buf[7] == 0)
    // the last 12 bytes of out are "abcdefghijkl": the rest did not fit
    check(p.out[n - 13] == 0xee && p.out[n - 12] == b'a' && p.out[n - 1] == b'l')
    // half: 65000 + 26; wide: w * 81 + s1 * 27 + s2 * 9 + s3 * 3 + s4, sent
    // after each write being n - 5, n + 2, n + 9, n + 14
    check(p.half == 65026)
    let n64 = n as u64
    check(p.wide == 0x1_0000_0001 * 81 + (n64 - 5) * 27 + (n64 + 2) * 9 + (n64 + 9) * 3 + n64 + 14)
    seen[at] = p.pos as u32
    seen[at + 1] = p.sent as u32
    seen[at + 2] = p.writes as u32 << 8 | p.reads as u32
    seen[at + 3] = p.wide as u32
    seen[at + 4] = (p.wide >> 32) as u32
    for i in 0..8 { tail[at / 5 * 8 + i] = p.out[n - 8 + i] }
}

// The same without a task: eleven values live across calls, so some are
// in spill slots, and each is stored beyond 600 bytes of padding.
struct Far {
    pad: [u8; 600],
    a: u32,
    b: u32,
    w: u64,
    c: u32,
    d: u32,
    h: u16,
}

static var sink: u32 = 0

// The running sum of its arguments.
fn step(x: u32) -> u32 {
    sink = sink +% x
    sink
}

fn stir(p: &mut Far, q: &mut Far, x: u32) -> u32 {
    let a = step(x)
    let b = step(a ^ 1)
    let c = step(b ^ 2)
    let d = step(c ^ 3)
    let e = step(d ^ 4)
    let f = step(e ^ 5)
    let g = step(f ^ 6)
    let h = step(g ^ 7)
    let i = step(h ^ 8)
    let j = step(i ^ 9)
    let w = (a as u64) << 32 | b as u64
    let k = step(j)
    p.a = a
    q.a = j
    p.b = b
    q.b = i
    p.w = w +% q.w
    q.w = p.w +% (c as u64)
    p.c = c +% q.d
    q.c = h
    p.d = d
    q.d = g +% p.h as u32
    p.h = e as u16
    q.h = f as u16
    a ^ b ^ c ^ d ^ e ^ f ^ g ^ h ^ i ^ j ^ k
}

// From sink = 0 and x = 1 the sums are a = 1, b = 1 + 0, c = 1 + 3 = 4,
// d = 4 + 7 = 11, e = 11 + 15 = 26, f = 26 + 31 = 57, g = 57 + 63 = 120,
// h = 120 + 127 = 247, i = 247 + 255 = 502, j = 502 + 511 = 1013 and
// k = 1013 + 1013 = 2026; their xor is 1354.
fn far() {
    var p: Far = Far { pad: [0; 600], a: 0, b: 0, w: 5, c: 0, d: 7, h: 9 }
    var q: Far = Far { pad: [0; 600], a: 0, b: 0, w: 11, c: 0, d: 13, h: 15 }
    check(stir(&mut p, &mut q, 1) == 1354)
    check(p.a == 1 && q.a == 1013 && p.b == 1 && q.b == 502)
    check(p.w == 0x1_0000_000c)      // (1 << 32 | 1) + 11
    check(q.w == 0x1_0000_0010)      // p.w + c
    check(p.c == 17 && q.c == 247)   // c + 13; h
    check(p.d == 11 && q.d == 129)   // d; g + 9
    check(p.h == 26 && q.h == 57)
    check(p.pad[599] == 0 && q.pad[599] == 0)
    // twice more, so that stir stays a function of its own: only a and b
    // of each are told apart here
    let s = sink
    let r = stir(&mut q, &mut p, 0)
    check(q.a == s && q.b == s +% (s ^ 1))
    check(stir(&mut p, &mut q, 0) != r)
}

// 512: beyond ARMv6-M's 124; 4608: beyond ARMv8-M Main's 4095 too.
fn main() {
    run<512>(0)
    run<4608>(5)
    far()
}
