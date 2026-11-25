// std.fmt.ryu: shortest round-trip IEEE-754 decimal formatting from raw
// 32-bit and 64-bit float bit patterns (Burger-Dybvig / Ryu interval
// algorithm over fixed-size multi-precision integers). Pure integer code,
// so it runs identically on 32-bit targets and 64-bit hosts.

// Fixed-capacity unsigned big integer: 42 x 32-bit limbs = 1344 bits,
// sufficient for every IEEE-754 f64 (max 1076 bits for 5e-324 and
// 1027 bits for 1.7976931348623157e308).
struct Big {
    w: [u32; 42],
    n: usize,
}

fn big_zero() -> Big {
    Big { w: [0; 42], n: 0 }
}

fn big_from_u64(v: u64) -> Big {
    var b = big_zero()
    if v == 0 { return b }
    b.w[0] = v as u32
    let hi = (v >> 32) as u32
    if hi != 0 {
        b.w[1] = hi
        b.n = 2
    } else {
        b.n = 1
    }
    b
}

fn big_trim(b: &mut Big) {
    while b.n > 0 && b.w[b.n - 1] == 0 {
        b.n -= 1
    }
}

fn big_cmp(a: &Big, b: &Big) -> i8 {
    if a.n < b.n { return -1 }
    if a.n > b.n { return 1 }
    var i = a.n
    while i > 0 {
        i -= 1
        if a.w[i] < b.w[i] { return -1 }
        if a.w[i] > b.w[i] { return 1 }
    }
    0
}

fn big_add(a: &Big, b: &Big) -> Big {
    var out = big_zero()
    let m = if a.n > b.n { a.n } else { b.n }
    var carry: u64 = 0
    var i: usize = 0
    while i < m {
        let av: u64 = if i < a.n { a.w[i] as u64 } else { 0 }
        let bv: u64 = if i < b.n { b.w[i] as u64 } else { 0 }
        let s = av + bv + carry
        out.w[i] = s as u32
        carry = s >> 32
        i += 1
    }
    if carry != 0 && m < 42 {
        out.w[m] = carry as u32
        out.n = m + 1
    } else {
        out.n = m
    }
    big_trim(&mut out)
    out
}

// Assumes a >= b.
fn big_sub_assign(a: &mut Big, b: &Big) {
    var borrow: u64 = 0
    var i: usize = 0
    while i < a.n {
        let av = a.w[i] as u64
        let bv: u64 = if i < b.n { b.w[i] as u64 } else { 0 }
        let sub = bv + borrow
        if av >= sub {
            a.w[i] = (av - sub) as u32
            borrow = 0
        } else {
            a.w[i] = ((1 << 32) + av - sub) as u32
            borrow = 1
        }
        i += 1
    }
    big_trim(a)
}

fn big_mul_u32(b: &mut Big, k: u32) {
    if b.n == 0 || k == 1 { return }
    if k == 0 {
        b.n = 0
        return
    }
    let kk = k as u64
    var carry: u64 = 0
    var i: usize = 0
    while i < b.n {
        let p = (b.w[i] as u64) * kk + carry
        b.w[i] = p as u32
        carry = p >> 32
        i += 1
    }
    if carry != 0 && b.n < 42 {
        b.w[b.n] = carry as u32
        b.n += 1
    }
}

fn big_shl(b: &mut Big, bits: u32) {
    if b.n == 0 || bits == 0 { return }
    let words = (bits >> 5) as usize
    let rem = bits & 31
    if words > 0 {
        var i = b.n
        while i > 0 {
            i -= 1
            if i + words < 42 { b.w[i + words] = b.w[i] }
        }
        var z: usize = 0
        while z < words && z < 42 {
            b.w[z] = 0
            z += 1
        }
        b.n = if b.n + words < 42 { b.n + words } else { 42 }
    }
    if rem > 0 {
        var carry: u32 = 0
        var i: usize = 0
        while i < b.n {
            let v = b.w[i]
            b.w[i] = (v << rem) | carry
            carry = v >> (32 - rem)
            i += 1
        }
        if carry != 0 && b.n < 42 {
            b.w[b.n] = carry
            b.n += 1
        }
    }
    big_trim(b)
}

fn big_mul_pow10(b: &mut Big, exp: u32) {
    var e = exp
    while e >= 9 {
        big_mul_u32(b, 1000000000)
        e -= 9
    }
    if e > 0 {
        var p: u32 = 1
        while e > 0 {
            p *= 10
            e -= 1
        }
        big_mul_u32(b, p)
    }
}

struct Out {
    buf: &mut [u8],
    pos: usize,
}

fn put_byte(w: &mut Out, b: u8) {
    if w.pos < w.buf.len() {
        w.buf[w.pos] = b
    }
    w.pos += 1
}

fn put_bytes(w: &mut Out, s: &[u8]) {
    for b in s { put_byte(w, b) }
}

fn put_u32_dec(w: &mut Out, v: u32) {
    var d: [u8; 10] = [0; 10]
    var n: usize = 0
    var x = v
    loop {
        d[n] = 48 + (x % 10) as u8
        n += 1
        x = x / 10
        if x == 0 { break }
    }
    while n > 0 {
        n -= 1
        put_byte(w, d[n])
    }
}

// Floor of (x * 19728) / 65536 ≈ floor(x * log10(2)).
fn estimate_log10_pow2(x: i32) -> i32 {
    let prod = (x as i64) * 19728
    if prod >= 0 {
        (prod >> 16) as i32
    } else {
        -(((0 - prod + 65535) >> 16) as i32)
    }
}

fn highest_bit_u64(v: u64) -> i32 {
    var x = v
    var b: i32 = 0
    while x > 1 {
        x = x >> 1
        b += 1
    }
    b
}

// Core shortest round-trip decimal generator for positive finite float
// m * 2^e2 with round-to-even ties.
fn format_finite(
    neg: bool,
    m: u64,
    e2: i32,
    lower_closer: bool,
    out: &mut [u8],
) -> usize {
    let is_even = (m & 1) == 0
    var r = big_zero()
    var s = big_zero()
    var mp = big_zero()
    var mm = big_zero()

    if e2 >= 0 {
        let sh = e2 as u32
        if !lower_closer {
            r = big_from_u64(m)
            big_shl(&mut r, sh + 1)
            s = big_from_u64(2)
            mp = big_from_u64(1)
            big_shl(&mut mp, sh)
            mm = big_from_u64(1)
            big_shl(&mut mm, sh)
        } else {
            r = big_from_u64(m)
            big_shl(&mut r, sh + 2)
            s = big_from_u64(4)
            mp = big_from_u64(1)
            big_shl(&mut mp, sh + 1)
            mm = big_from_u64(1)
            big_shl(&mut mm, sh)
        }
    } else {
        let sh = (0 - e2) as u32
        if !lower_closer {
            r = big_from_u64(m << 1)
            s = big_from_u64(1)
            big_shl(&mut s, sh + 1)
            mp = big_from_u64(1)
            mm = big_from_u64(1)
        } else {
            r = big_from_u64(m << 2)
            s = big_from_u64(1)
            big_shl(&mut s, sh + 2)
            mp = big_from_u64(2)
            mm = big_from_u64(1)
        }
    }

    let bit_len = highest_bit_u64(m)
    var k = estimate_log10_pow2(e2 + bit_len)
    if k > 0 {
        big_mul_pow10(&mut s, k as u32)
    } else if k < 0 {
        let p = (0 - k) as u32
        big_mul_pow10(&mut r, p)
        big_mul_pow10(&mut mp, p)
        big_mul_pow10(&mut mm, p)
    }

    // Scale fixup: ensure s represents the smallest 10^k above the upper bound.
    loop {
        let hi = big_add(&r, &mp)
        let c = big_cmp(&hi, &s)
        if (is_even && c >= 0) || (!is_even && c > 0) {
            big_mul_u32(&mut s, 10)
            k += 1
        } else {
            break
        }
    }
    loop {
        var hi10 = big_add(&r, &mp)
        big_mul_u32(&mut hi10, 10)
        let c = big_cmp(&hi10, &s)
        if (is_even && c < 0) || (!is_even && c <= 0) {
            big_mul_u32(&mut r, 10)
            big_mul_u32(&mut mp, 10)
            big_mul_u32(&mut mm, 10)
            k -= 1
        } else {
            break
        }
    }

    // Emit shortest round-trip decimal digits.
    var digits: [u8; 24] = [0; 24]
    var ndigits: usize = 0
    while ndigits < 24 {
        big_mul_u32(&mut r, 10)
        big_mul_u32(&mut mp, 10)
        big_mul_u32(&mut mm, 10)
        var d: u8 = 0
        while big_cmp(&r, &s) >= 0 {
            big_sub_assign(&mut r, &s)
            d += 1
        }
        let c_lo = big_cmp(&r, &mm)
        let low = if is_even { c_lo <= 0 } else { c_lo < 0 }
        let r_plus = big_add(&r, &mp)
        let c_hi = big_cmp(&r_plus, &s)
        let high = if is_even { c_hi >= 0 } else { c_hi > 0 }

        if !low && !high {
            digits[ndigits] = d
            ndigits += 1
        } else if low && !high {
            digits[ndigits] = d
            ndigits += 1
            break
        } else if !low && high {
            digits[ndigits] = d + 1
            ndigits += 1
            break
        } else {
            // Both bounds satisfied: pick closer to exact value, tie to even.
            var r2 = r
            big_shl(&mut r2, 1)
            let ct = big_cmp(&r2, &s)
            if ct < 0 {
                digits[ndigits] = d
            } else if ct > 0 {
                digits[ndigits] = d + 1
            } else if (d & 1) == 0 {
                digits[ndigits] = d
            } else {
                digits[ndigits] = d + 1
            }
            ndigits += 1
            break
        }
    }

    // Render sign + fixed or scientific notation.
    var w = Out { buf: out, pos: 0 }
    if neg { put_byte(&mut w, 45) }
    let exp10 = k - 1

    if exp10 >= -4 && exp10 < 16 {
        if k >= ndigits as i32 {
            var i: usize = 0
            while i < ndigits {
                put_byte(&mut w, 48 + digits[i])
                i += 1
            }
            var z = (k as usize) - ndigits
            while z > 0 {
                put_byte(&mut w, 48)
                z -= 1
            }
            put_byte(&mut w, 46)
            put_byte(&mut w, 48)
        } else if k > 0 {
            let split = k as usize
            var i: usize = 0
            while i < split {
                put_byte(&mut w, 48 + digits[i])
                i += 1
            }
            put_byte(&mut w, 46)
            while i < ndigits {
                put_byte(&mut w, 48 + digits[i])
                i += 1
            }
        } else {
            put_byte(&mut w, 48)
            put_byte(&mut w, 46)
            var z = (0 - k) as usize
            while z > 0 {
                put_byte(&mut w, 48)
                z -= 1
            }
            var i: usize = 0
            while i < ndigits {
                put_byte(&mut w, 48 + digits[i])
                i += 1
            }
        }
    } else {
        put_byte(&mut w, 48 + digits[0])
        if ndigits > 1 {
            put_byte(&mut w, 46)
            var i: usize = 1
            while i < ndigits {
                put_byte(&mut w, 48 + digits[i])
                i += 1
            }
        }
        put_byte(&mut w, 101) // 'e'
        if exp10 < 0 {
            put_byte(&mut w, 45)
            put_u32_dec(&mut w, (0 - exp10) as u32)
        } else {
            put_u32_dec(&mut w, exp10 as u32)
        }
    }
    w.pos
}

// Formats an IEEE-754 binary64 bit pattern into `out` using shortest
// round-trip decimal representation. Returns bytes written (or needed).
pub fn format_f64_bits(bits: u64, out: &mut [u8]) -> usize {
    let neg = (bits >> 63) != 0
    let biased = ((bits >> 52) & 0x7FF) as u32
    let frac = bits & 0x000F_FFFF_FFFF_FFFF

    var w = Out { buf: out, pos: 0 }
    if biased == 0x7FF {
        if frac != 0 {
            put_bytes(&mut w, "NaN")
        } else if neg {
            put_bytes(&mut w, "-inf")
        } else {
            put_bytes(&mut w, "inf")
        }
        return w.pos
    }
    if biased == 0 && frac == 0 {
        if neg {
            put_bytes(&mut w, "-0.0")
        } else {
            put_bytes(&mut w, "0.0")
        }
        return w.pos
    }
    let m: u64 = if biased == 0 { frac } else { (1 << 52) | frac }
    let e2: i32 = if biased == 0 { -1074 } else { (biased as i32) - 1075 }
    let lower_closer = frac == 0 && biased > 1
    format_finite(neg, m, e2, lower_closer, out)
}

// Formats an IEEE-754 binary32 bit pattern into `out` using shortest
// round-trip decimal representation. Returns bytes written (or needed).
pub fn format_f32_bits(bits: u32, out: &mut [u8]) -> usize {
    let neg = (bits >> 31) != 0
    let biased = (bits >> 23) & 0xFF
    let frac = bits & 0x007F_FFFF

    var w = Out { buf: out, pos: 0 }
    if biased == 0xFF {
        if frac != 0 {
            put_bytes(&mut w, "NaN")
        } else if neg {
            put_bytes(&mut w, "-inf")
        } else {
            put_bytes(&mut w, "inf")
        }
        return w.pos
    }
    if biased == 0 && frac == 0 {
        if neg {
            put_bytes(&mut w, "-0.0")
        } else {
            put_bytes(&mut w, "0.0")
        }
        return w.pos
    }
    let m: u64 = if biased == 0 { frac as u64 } else { ((1 << 23) | frac) as u64 }
    let e2: i32 = if biased == 0 { -149 } else { (biased as i32) - 150 }
    let lower_closer = frac == 0 && biased > 1
    format_finite(neg, m, e2, lower_closer, out)
}
