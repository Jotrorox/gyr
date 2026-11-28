// mote: build --asm
// A loop's constants and copies (docs/host.md §17, round 2), with opt =
// "speed": the remainder by 1600016 and the division by 1000003 read their
// multipliers and the remainder's divisor from registers made once before
// the loop (no movk in it); the multiply by 3 stays an add of a shifted
// operand; 0.0625 (two instructions to make) is a V register made before
// the loop, 0.5 an fmov immediate where it is used, 0.0 fmov from wzr; r
// copied into xs_next's temporary and back is one register (no mov in the
// loop); a slice's pointer and length go straight into their registers; a
// digit pushed has no uxtb before its strb (the store alone reads it).
use os.stdio

static var SEED: u64 = 12345
static var TEXT: [u8; 12] = [104, 105, 32, 116, 104, 101, 114, 101, 32, 121, 111, 117]

fn xs_next(x: u64) -> u64 {
    var v = x
    v ^= v << 13
    v ^= v >> 7
    v ^= v << 17
    v
}

fn mix(n: u32) -> u64 {
    var r = SEED
    var a: u64 = 0
    for i in 0..n {
        r = xs_next(r)
        a = a +% r % 1600016 +% r / 1000003 +% (i as u64) * 3
    }
    a
}

fn fall(n: u32) -> f32 {
    var y: f32 = 100.0
    var v: f32 = 0.0
    let zero: f32 = 0.0
    for i in 0..n {
        v = v - 0.0625
        y = y + v
        if y < 0.0 { y = zero - y * 0.5 }
    }
    y
}

fn words(s: &[u8]) -> usize {
    var n: usize = 0
    var start: usize = 0
    for i in 0..s.len() {
        if s[i] == 32 {
            let w = &s[start..i]
            n += w.len()
            start = i + 1
        }
    }
    n
}

fn digits(v: u64, out: &mut [u8; >..]) {
    var d = v
    while d > 0 {
        out.push(b'0' + (d % 10) as u8)
        d /= 10
    }
}

fn main() {
    let t = mix(1000) +% fall(500) as u64 +% words(&TEXT) as u64
    var buf: [u8; >..] = []
    digits(t, &mut buf)
    if t == 7 && buf.len() == 1 { stdio.out("seven\n") }
}
