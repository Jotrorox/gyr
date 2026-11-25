// std.fmt.float: Host shortest round-trip f32/f64 decimal formatting.
//
// Extracts exact IEEE-754 binary64/binary32 bit patterns using pure
// exact power-of-two scaling (zero unsafe, zero rounding loss) and
// delegates to std.fmt.ryu for shortest round-trip decimal formatting.
use fmt.ryu

// Exact powers of two for binary exponent extraction.
fn pow2_f64(exp: i32) -> f64 {
    var v: f64 = 1.0
    var base: f64 = if exp >= 0 { 2.0 } else { 0.5 }
    var n: u32 = if exp >= 0 { exp as u32 } else { (0 - exp) as u32 }
    while n > 0 {
        if (n & 1) != 0 { v = v * base }
        base = base * base
        n = n >> 1
    }
    v
}

// Extracts the exact IEEE-754 binary64 bit representation of `val`.
pub fn f64_to_bits(val: f64) -> u64 {
    if val != val {
        return 0x7FF8_0000_0000_0000
    }
    if val == 0.0 {
        let one: f64 = 1.0
        let inv = one / val
        return if inv < 0.0 { 0x8000_0000_0000_0000 } else { 0 }
    }
    let neg = val < 0.0
    var x: f64 = if neg { -val } else { val }
    let sign_bit: u64 = if neg { 0x8000_0000_0000_0000 } else { 0 }

    // Infinity check: +inf * 0.5 == +inf for nonzero finite-or-inf x.
    if x * 0.5 == x {
        return sign_bit | 0x7FF0_0000_0000_0000
    }

    // Binary search exact power-of-two exponent so x lands in [1.0, 2.0).
    // Multiplying/dividing by exact powers of two preserves all 53 significand bits.
    var exp: i32 = 0
    // Lift subnormals into normal range by multiplying by 2^54.
    let min_normal = pow2_f64(-1022)
    if x < min_normal {
        x = x * pow2_f64(54)
        exp -= 54
    }

    let steps: [i32; 10] = [512, 256, 128, 64, 32, 16, 8, 4, 2, 1]
    for i in 0..10 {
        let s = steps[i]
        let hi = pow2_f64(s)
        if x >= hi {
            x = x * pow2_f64(0 - s)
            exp += s
        } else {
            let lo = pow2_f64(0 - s)
            if x < lo {
                x = x * hi
                exp -= s
            }
        }
    }
    if x >= 2.0 {
        x = x * 0.5
        exp += 1
    } else if x < 1.0 {
        x = x * 2.0
        exp -= 1
    }

    // Now 1.0 <= x < 2.0; x * 2^52 is an exact integer in [2^52, 2^53).
    let sig = (x * 4503599627370496.0) as u64
    if exp >= -1022 {
        let biased = (exp + 1023) as u64
        let frac = sig & 0x000F_FFFF_FFFF_FFFF
        sign_bit | (biased << 52) | frac
    } else {
        let shift = (-1022 - exp) as u32
        let frac = sig >> shift
        sign_bit | frac
    }
}

// Extracts the exact IEEE-754 binary32 bit representation of `val`.
pub fn f32_to_bits(val: f32) -> u32 {
    if val != val {
        return 0x7FC0_0000
    }
    if val == 0.0 {
        let one: f32 = 1.0
        let inv = one / val
        return if inv < 0.0 { 0x8000_0000 } else { 0 }
    }
    let neg = val < 0.0
    var x: f32 = if neg { -val } else { val }
    let sign_bit: u32 = if neg { 0x8000_0000 } else { 0 }
    if x * 0.5 == x {
        return sign_bit | 0x7F80_0000
    }

    // Exact widen to f64 preserves all 24 significand bits and exponent.
    let bits64 = f64_to_bits(x as f64)
    let exp64 = (((bits64 >> 52) & 0x7FF) as i32) - 1023
    let sig24 = (((1 << 52) | (bits64 & 0x000F_FFFF_FFFF_FFFF)) >> 29) as u32
    if exp64 >= -126 {
        let biased32 = (exp64 + 127) as u32
        sign_bit | (biased32 << 23) | (sig24 & 0x007F_FFFF)
    } else {
        let shift = (-126 - exp64) as u32
        sign_bit | (sig24 >> shift)
    }
}

// Formats `val: f64` into `out` using shortest round-trip decimal notation.
pub fn format_f64(val: f64, out: &mut [u8]) -> usize {
    ryu.format_f64_bits(f64_to_bits(val), out)
}

// Formats `val: f32` into `out` using shortest round-trip decimal notation.
pub fn format_f32(val: f32, out: &mut [u8]) -> usize {
    ryu.format_f32_bits(f32_to_bits(val), out)
}

// Direct bit-pattern entry points (also usable on targets without FPU64).
pub fn format_f64_bits(bits: u64, out: &mut [u8]) -> usize {
    ryu.format_f64_bits(bits, out)
}

pub fn format_f32_bits(bits: u32, out: &mut [u8]) -> usize {
    ryu.format_f32_bits(bits, out)
}
