// fmt.float: a format call's f32 and f64 arguments as the shortest text
// that reads back as the same value (fmt.ryu), and their bit patterns
// (docs/fmt.md §11.3). A program that formats a float imports it:
//
//     use fmt
//     use fmt.float
//     fmt.write(&mut line, "t = {} s", t)      // t: f32 -> "t = 0.1 s"
//
// The checker sends a float argument of fmt.write here; a separate module
// so that a program that formats no float loads neither it nor fmt.ryu.
// Only a part or host with the float in hardware (CAPS.fpu32, fpu64) has
// such a value, so only there is any of this code reached.

use fmt
use fmt.ryu

// v's IEEE 754 binary32 bit pattern, by arithmetic: v scaled by powers of
// two (each exact) until its significand is an integer, which converts
// exactly. NaN gives the quiet NaN 0x7FC00000.
pub fn f32_bits(v: f32) -> u32 {
    if v != v { return 0x7FC0_0000 }
    let one: f32 = 1.0
    let neg = v < 0.0 || (v == 0.0 && one / v < 0.0)
    let sign: u32 = if neg { 0x8000_0000 } else { 0 }
    var x = if neg { -v } else { v }
    if x == 0.0 { return sign }
    if x * 0.5 == x { return sign | 0x7F80_0000 }   // an infinity
    // x = 1.f x 2^e, x scaled into [1, 2) by powers of two: exact both ways
    var e: i32 = 0
    while x >= 65536.0 {
        x = x * 0.0000152587890625   // 2^-16
        e += 16
    }
    while x >= 2.0 {
        x = x * 0.5
        e += 1
    }
    while x < 0.0000152587890625 {
        x = x * 65536.0
        e -= 16
    }
    while x < 1.0 {
        x = x * 2.0
        e -= 1
    }
    if e < -126 {
        // a subnormal: x x 2^(e + 149) is its significand, below 2^23
        var k = e + 149
        while k > 0 {
            x = x * 2.0
            k -= 1
        }
        return sign | (x as u32)
    }
    let m = ((x - 1.0) * 8388608.0) as u32   // 2^23: exact
    sign | (((e + 127) as u32) << 23) | m
}

// v's IEEE 754 binary64 bit pattern, the same way.
pub fn f64_bits(v: f64) -> u64 {
    if v != v { return 0x7FF8_0000_0000_0000 }
    let one: f64 = 1.0
    let neg = v < 0.0 || (v == 0.0 && one / v < 0.0)
    let sign: u64 = if neg { 0x8000_0000_0000_0000 } else { 0 }
    var x = if neg { -v } else { v }
    if x == 0.0 { return sign }
    if x * 0.5 == x { return sign | 0x7FF0_0000_0000_0000 }
    var e: i32 = 0
    while x >= 4294967296.0 {
        x = x * 0.00000000023283064365386962890625   // 2^-32
        e += 32
    }
    while x >= 2.0 {
        x = x * 0.5
        e += 1
    }
    while x < 0.00000000023283064365386962890625 {
        x = x * 4294967296.0
        e -= 32
    }
    while x < 1.0 {
        x = x * 2.0
        e -= 1
    }
    if e < -1022 {
        // a subnormal: x x 2^(e + 1074) is its significand, below 2^52
        var k = e + 1074
        while k > 0 {
            x = x * 2.0
            k -= 1
        }
        return sign | (x as u64)
    }
    let m = ((x - 1.0) * 4503599627370496.0) as u64   // 2^52: exact
    sign | (((e + 1023) as u64) << 52) | m
}

// The text of a binary32's bits ("0.1", "1e-45", "NaN").
pub fn add_f32_bits(w: &mut fmt.Writer, bits: u32) {
    var buf: [u8; 24] = [0; 24]
    let n = ryu.format32(bits, &mut buf)
    fmt.add_str(w, &buf[0..n])
}

// The text of a binary64's bits ("0.1", "5e-324", "1.7976931348623157e308").
pub fn add_f64_bits(w: &mut fmt.Writer, bits: u64) {
    var buf: [u8; 32] = [0; 32]
    let n = ryu.format64(bits, &mut buf)
    fmt.add_str(w, &buf[0..n])
}

// A format call's f32.
pub fn add_f32(w: &mut fmt.Writer, v: f32) { add_f32_bits(w, f32_bits(v)) }

// A format call's f64: THE SHIM for task 77 (docs/fmt.md §11.3). The f64
// type is task 77's; until it gives a value's bits (a bit cast), this one
// function takes them from f64_bits' arithmetic, which is exact. Wiring
// task 77's f64 means replacing f64_bits(v) here, nothing else: the
// checker already sends an f64 argument here (format_arg in src/check.c).
pub fn add_f64(w: &mut fmt.Writer, v: f64) { add_f64_bits(w, f64_bits(v)) }
