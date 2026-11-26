// mote: check --host macos-aarch64
// std.fmt.ryu against the committed tables (docs/fmt.md §11.4): 10 000
// random binary64 values and 10 000 random binary32 values with the
// shortest decimals the host's libc finds for them (test/fmt/ryu/table.c).
// Run natively by test/fmt/ryu/run.sh through mote test --host; each
// mismatch is printed, with the bits, the table's decimal and Ryu's.
use fmt.ryu
use os.stdio
use str

const F64: [u8] = comptime io.read_bytes("f64.txt")
const F32: [u8] = comptime io.read_bytes("f32.txt")

struct Line {
    bits: u64,
    digits: u64,
    exp: i32,
    next: usize,
}

fn hexval(c: u8) -> u64 {
    if c >= 97 { (c - 87) as u64 } else if c >= 65 { (c - 55) as u64 } else { (c - 48) as u64 }
}

// The line at t[at..] ("BITS DIGITS EXP"), or None at a comment or the end.
fn line(t: &[u8], at: usize) -> Line {
    var i = at
    var bits: u64 = 0
    while t[i] != 32 {
        bits = (bits << 4) | hexval(t[i])
        i += 1
    }
    i += 1
    var digits: u64 = 0
    while t[i] != 32 {
        digits = digits * 10 + ((t[i] - 48) as u64)
        i += 1
    }
    i += 1
    let neg = t[i] == 45
    if neg { i += 1 }
    var e: i32 = 0
    while t[i] != 10 {
        e = e * 10 + ((t[i] - 48) as i32)
        i += 1
    }
    Line { bits: bits, digits: digits, exp: if neg { 0 - e } else { e }, next: i + 1 }
}

fn skip(t: &[u8], at: usize) -> usize {
    var i = at
    while t[i] != 10 { i += 1 }
    i + 1
}

fn report(bits: u64, l: &Line, d: &ryu.Decimal) {
    var b: [u8; >..] = "mismatch "
    str.push_hex(&mut b, (bits >> 32) as u32, 8)
    str.push_hex(&mut b, bits as u32, 8)
    str.push_bytes(&mut b, ": table ")
    str.push_u64(&mut b, l.digits)
    b.push(101)
    str.push_i32(&mut b, l.exp)
    str.push_bytes(&mut b, ", ryu ")
    str.push_u64(&mut b, d.digits)
    b.push(101)
    str.push_i32(&mut b, d.exp)
    b.push(10)
    stdio.out(&b)
}

// Every line of t through check, the number of lines and of mismatches.
fn run(t: &[u8], wide: bool) -> (usize, usize) {
    var at: usize = 0
    var n: usize = 0
    var bad: usize = 0
    while at < t.len() {
        if t[at] == 35 {
            at = skip(t, at)
            continue
        }
        let l = line(t, at)
        at = l.next
        let d = if wide { ryu.d2d(l.bits) } else { ryu.f2d(l.bits as u32) }
        let neg = if wide { (l.bits >> 63) != 0 } else { ((l.bits >> 31) & 1) != 0 }
        if d.digits != l.digits || d.exp != l.exp || d.neg != neg {
            if bad < 10 { report(l.bits, &l, &d) }
            bad += 1
        }
        n += 1
    }
    (n, bad)
}

#[test]
fn ten_thousand_doubles() {
    let (n, bad) = run(&F64, true)
    assert(n == 10000)
    assert(bad == 0)
}

#[test]
fn ten_thousand_floats() {
    let (n, bad) = run(&F32, false)
    assert(n == 10000)
    assert(bad == 0)
}

// Each value's text reads back: the decimal of the table, laid out (the
// digits, a point or an exponent) as format64 lays it out, parsed again.
#[test]
fn texts_hold_the_digits() {
    var at: usize = 0
    var n: usize = 0
    while at < F64.len() && n < 2000 {
        if F64[at] == 35 {
            at = skip(&F64, at)
            continue
        }
        let l = line(&F64, at)
        at = l.next
        var buf: [u8; 32] = [0; 32]
        let k = ryu.format64(l.bits, &mut buf)
        assert(k <= 24)
        // the digits of the text, without sign, point, zeros in front and the exponent
        var digits: u64 = 0
        var i: usize = 0
        var seen = false
        while i < k && buf[i] != 101 {
            let c = buf[i]
            if c >= 48 && c <= 57 && (seen || c != 48) {
                digits = digits * 10 + ((c - 48) as u64)
                seen = true
            }
            i += 1
        }
        while digits % 10 == 0 { digits = digits / 10 }
        assert(digits == l.digits)
        n += 1
    }
    assert(n == 2000)
}
