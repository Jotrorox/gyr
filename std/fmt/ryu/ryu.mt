// fmt.ryu: the shortest decimal that reads back as the same binary32 or
// binary64 (docs/fmt.md §11), by Ryu (Ulf Adams, "Ryū: fast float-to-string
// conversion", PLDI 2018): the value's interval of decimals that round to
// it, scaled by a power of ten through a 125-bit multiplier of tables.mt,
// then the digits removed while the interval still holds a decimal with
// fewer, the last removed one deciding the rounding (half to even).
//
// It works on the bit patterns, u32 and u64, so it needs no float type and
// runs alike on every part and host; fmt.write's f32 conversion calls it
// with an f32's bits (fmt.f32_bits), f64's with a binary64's.
//
//     let d = ryu.d2d(0x3FB999999999999A)      // 0.1: d.digits 1, d.exp -1
//     var buf: [u8; 32] = [0; 32]
//     let n = ryu.format64(0x3FB999999999999A, &mut buf)   // "0.1"

// A finite value as digits x 10^exp, the digits the fewest that read back
// (no trailing zero, but 0 itself), and its sign.
pub struct Decimal {
    pub digits: u64,
    pub exp: i32,
    pub neg: bool,
}

// What a bit pattern is.
pub enum Kind {
    Finite,
    Zero,
    Inf,
    NaN,
}

// ---- the arithmetic ------------------------------------------------------------------

// The high and low words of a x b.
fn mul128(a: u64, b: u64) -> (u64, u64) {
    let a0 = a & 0xFFFF_FFFF
    let a1 = a >> 32
    let b0 = b & 0xFFFF_FFFF
    let b1 = b >> 32
    let p00 = a0 * b0
    let p01 = a0 * b1
    let p10 = a1 * b0
    let p11 = a1 * b1
    let mid = (p00 >> 32) + (p01 & 0xFFFF_FFFF) + (p10 & 0xFFFF_FFFF)
    let lo = (p00 & 0xFFFF_FFFF) | (mid << 32)
    let hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32)
    (hi, lo)
}

// (m x mul) >> j for the 128-bit multiplier mul = (lo, hi) of entry k of
// t, j at least 64 (Ryu's mulShift64; m below 2^55).
fn mul_shift(m: u64, t: &[u64], k: usize, j: u32) -> u64 {
    let (h0, _) = mul128(m, t[2 * k])
    let (h1, l1) = mul128(m, t[2 * k + 1])
    let sum = h0 +% l1
    let high = if sum < h0 { h1 + 1 } else { h1 }
    let d = j - 64
    if d == 0 { return sum }
    (high << (64 - d)) | (sum >> d)
}

// ceil(log2(5^e)) for 0 <= e <= 3528.
fn pow5bits(e: u32) -> u32 { ((((e as u64) * 1217359) >> 19) + 1) as u32 }

// floor(log10(2^e)) for 0 <= e <= 1650.
fn log10_pow2(e: u32) -> u32 { (((e as u64) * 78913) >> 18) as u32 }

// floor(log10(5^e)) for 0 <= e <= 2620.
fn log10_pow5(e: u32) -> u32 { (((e as u64) * 732923) >> 20) as u32 }

fn pow5_factor(v: u64) -> u32 {
    var x = v
    var c: u32 = 0
    while x != 0 && x % 5 == 0 {
        x = x / 5
        c += 1
    }
    c
}

fn multiple_of_pow5(v: u64, p: u32) -> bool { pow5_factor(v) >= p }

fn multiple_of_pow2(v: u64, p: u32) -> bool { (v & ((1 << (p as u64)) - 1)) == 0 }

// ---- the algorithm -------------------------------------------------------------------

// The shortest decimal of m2 x 2^e2 with the interval of a value whose
// stored mantissa is `mant` and biased exponent `bexp` (Ryu's d2d steps 2
// to 4; e2 already less 2 for the bounds' two extra bits).
fn shortest(m2: u64, e2: i32, mant: u64, bexp: u32) -> Decimal {
    let accept = (m2 & 1) == 0
    let mv = 4 * m2
    let mm_shift: u64 = if mant != 0 || bexp <= 1 { 1 } else { 0 }
    var vr: u64 = 0
    var vp: u64 = 0
    var vm: u64 = 0
    var e10: i32 = 0
    var vm_tz = false
    var vr_tz = false
    if e2 >= 0 {
        let ue = e2 as u32
        let q = log10_pow2(ue) - (if ue > 3 { 1 } else { 0 })
        e10 = q as i32
        let k = 125 + pow5bits(q) - 1
        let i = (q + k) - ue
        vr = mul_shift(4 * m2, &POW5_INV, q as usize, i)
        vp = mul_shift(4 * m2 + 2, &POW5_INV, q as usize, i)
        vm = mul_shift(4 * m2 - 1 - mm_shift, &POW5_INV, q as usize, i)
        if q <= 21 {
            // only one of mp, mv and mm can be a multiple of 5, if any
            if mv % 5 == 0 {
                vr_tz = multiple_of_pow5(mv, q)
            } else if accept {
                vm_tz = multiple_of_pow5(mv - 1 - mm_shift, q)
            } else if multiple_of_pow5(mv + 2, q) {
                vp -= 1
            }
        }
    } else {
        let ne = (0 - e2) as u32
        let q = log10_pow5(ne) - (if ne > 1 { 1 } else { 0 })
        e10 = (q as i32) + e2
        let i = ne - q
        let j = q + 125 - pow5bits(i)   // Ryu's q - k, k = pow5bits(i) - 125
        vr = mul_shift(4 * m2, &POW5, i as usize, j)
        vp = mul_shift(4 * m2 + 2, &POW5, i as usize, j)
        vm = mul_shift(4 * m2 - 1 - mm_shift, &POW5, i as usize, j)
        if q <= 1 {
            // mv = 4 m2 has at least two trailing zero bits
            vr_tz = true
            if accept {
                vm_tz = mm_shift == 1
            } else {
                vp -= 1
            }
        } else if q < 63 {
            vr_tz = multiple_of_pow2(mv, q)
        }
    }
    // step 4: the fewest digits still in the interval
    var removed: i32 = 0
    var last: u64 = 0
    var out: u64 = 0
    if vm_tz || vr_tz {
        // the general case (~0.7 %)
        loop {
            if vp / 10 <= vm / 10 { break }
            vm_tz = vm_tz && vm % 10 == 0
            vr_tz = vr_tz && last == 0
            last = vr % 10
            vr = vr / 10
            vp = vp / 10
            vm = vm / 10
            removed += 1
        }
        if vm_tz {
            while vm % 10 == 0 {
                vr_tz = vr_tz && last == 0
                last = vr % 10
                vr = vr / 10
                vp = vp / 10
                vm = vm / 10
                removed += 1
            }
        }
        if vr_tz && last == 5 && vr % 2 == 0 {
            last = 4   // the exact value is ...50..0: round half to even
        }
        let up = (vr == vm && (!accept || !vm_tz)) || last >= 5
        out = vr + (if up { 1 } else { 0 })
    } else {
        var up = false
        if vp / 100 > vm / 100 {
            up = vr % 100 >= 50
            vr = vr / 100
            vp = vp / 100
            vm = vm / 100
            removed += 2
        }
        loop {
            if vp / 10 <= vm / 10 { break }
            up = vr % 10 >= 5
            vr = vr / 10
            vp = vp / 10
            vm = vm / 10
            removed += 1
        }
        out = vr + (if vr == vm || up { 1 } else { 0 })
    }
    Decimal { digits: out, exp: e10 + removed, neg: false }
}

// What a binary64 bit pattern holds.
pub fn kind64(bits: u64) -> Kind {
    let e = (bits >> 52) & 0x7FF
    let m = bits & 0x000F_FFFF_FFFF_FFFF
    if e == 0x7FF { return if m == 0 { Kind.Inf } else { Kind.NaN } }
    if e == 0 && m == 0 { return Kind.Zero }
    Kind.Finite
}

// What a binary32 bit pattern holds.
pub fn kind32(bits: u32) -> Kind {
    let e = (bits >> 23) & 0xFF
    let m = bits & 0x7F_FFFF
    if e == 0xFF { return if m == 0 { Kind.Inf } else { Kind.NaN } }
    if e == 0 && m == 0 { return Kind.Zero }
    Kind.Finite
}

// The shortest decimal of a finite binary64 (0 for a zero; an infinity or
// a NaN is no decimal: ask kind64 first).
pub fn d2d(bits: u64) -> Decimal {
    let neg = (bits >> 63) != 0
    let bexp = ((bits >> 52) & 0x7FF) as u32
    let mant = bits & 0x000F_FFFF_FFFF_FFFF
    if bexp == 0 && mant == 0 { return Decimal { digits: 0, exp: 0, neg: neg } }
    var d = if bexp == 0 {
        shortest(mant, 1 - 1023 - 52 - 2, mant, bexp)
    } else {
        shortest((1 << 52) | mant, (bexp as i32) - 1023 - 52 - 2, mant, bexp)
    }
    d.neg = neg
    d
}

// The shortest decimal of a finite binary32: its own interval, not a
// binary64's (0.1f is 0.1, not 0.10000000149011612).
pub fn f2d(bits: u32) -> Decimal {
    let neg = (bits >> 31) != 0
    let bexp = (bits >> 23) & 0xFF
    let mant = (bits & 0x7F_FFFF) as u64
    if bexp == 0 && mant == 0 { return Decimal { digits: 0, exp: 0, neg: neg } }
    var d = if bexp == 0 {
        shortest(mant, 1 - 127 - 23 - 2, mant, bexp)
    } else {
        shortest((1 << 23) | mant, (bexp as i32) - 127 - 23 - 2, mant, bexp)
    }
    d.neg = neg
    d
}

// ---- the text ------------------------------------------------------------------------

struct Out {
    buf: &mut [u8],
    pos: usize,
}

// Bytes past the buffer are counted, not written (fmt.write's rule).
fn put(w: &mut Out, b: u8) {
    if w.pos < w.buf.len() { w.buf[w.pos] = b }
    w.pos += 1
}

fn puts(w: &mut Out, s: &[u8]) {
    for b in s { put(w, b) }
}

// The text of a value: NaN, inf, -inf; 0.0 and -0.0; otherwise the
// digits in decimal notation when the value is at least 1e-4 and below
// 1e16 ("123.0", "0.001", "3.141592653589793"), else in scientific
// notation ("1e16", "1.5e-7", "5e-324"): Rust's Debug form, so that the
// text always reads back as a float and says so.
fn text(w: &mut Out, k: Kind, d: Decimal) {
    match k {
        Kind.NaN => {
            puts(w, "NaN")
            return
        }
        Kind.Inf => {
            if d.neg { put(w, 45) }
            puts(w, "inf")
            return
        }
        _ => {}
    }
    if d.neg { put(w, 45) }
    if d.digits == 0 {
        puts(w, "0.0")
        return
    }
    var ds: [u8; 20] = [0; 20]
    var n: usize = 0
    var x = d.digits
    while x != 0 {
        ds[19 - n] = 48 + (x % 10) as u8
        x = x / 10
        n += 1
    }
    let first = 20 - n
    let sci = d.exp + (n as i32) - 1
    if sci < -4 || sci >= 16 {
        put(w, ds[first])
        if n > 1 {
            put(w, 46)
            var i = first + 1
            while i < 20 {
                put(w, ds[i])
                i += 1
            }
        }
        put(w, 101)
        var e = sci
        if e < 0 {
            put(w, 45)
            e = 0 - e
        }
        if e >= 100 { put(w, 48 + (e / 100) as u8) }
        if e >= 10 { put(w, 48 + (e / 10 % 10) as u8) }
        put(w, 48 + (e % 10) as u8)
        return
    }
    if d.exp >= 0 {
        var i = first
        while i < 20 {
            put(w, ds[i])
            i += 1
        }
        var z: i32 = 0
        while z < d.exp {
            put(w, 48)
            z += 1
        }
        puts(w, ".0")
        return
    }
    if sci >= 0 {
        let point = first + (sci as usize) + 1
        var i = first
        while i < 20 {
            if i == point { put(w, 46) }
            put(w, ds[i])
            i += 1
        }
        return
    }
    puts(w, "0.")
    var z: i32 = 1
    while z < 0 - sci {
        put(w, 48)
        z += 1
    }
    var i = first
    while i < 20 {
        put(w, ds[i])
        i += 1
    }
}

// The text of a binary64 into out, its length the result (bytes past out
// are counted, not written: at most 24 are needed).
pub fn format64(bits: u64, out: &mut [u8]) -> usize {
    var w = Out { buf: out, pos: 0 }
    let k = kind64(bits)
    let d = match k {
        Kind.Finite => d2d(bits),
        _ => Decimal { digits: 0, exp: 0, neg: (bits >> 63) != 0 },
    }
    text(&mut w, k, d)
    w.pos
}

// The text of a binary32 (at most 15 bytes).
pub fn format32(bits: u32, out: &mut [u8]) -> usize {
    var w = Out { buf: out, pos: 0 }
    let k = kind32(bits)
    let d = match k {
        Kind.Finite => f2d(bits),
        _ => Decimal { digits: 0, exp: 0, neg: (bits >> 31) != 0 },
    }
    text(&mut w, k, d)
    w.pos
}
