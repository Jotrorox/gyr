// The buffer formatter under `mote test` (docs/fmt.md §9): every
// conversion against text written by hand, the braces, and a buffer too
// small, which is a result and never a trap.
use fmt
use std.str

#[test]
fn text_alone_and_braces() {
    var b: [u8; 32] = [0; 32]
    assert(str.eq(&b[0..fmt.write(&mut b, "").unwrap()], ""))
    assert(str.eq(&b[0..fmt.write(&mut b, "plain").unwrap()], "plain"))
    assert(str.eq(&b[0..fmt.write(&mut b, "{{}} {{a}}").unwrap()], "{} {a}"))
    assert(str.eq(&b[0..fmt.write(&mut b, "{{{}}}", 7 as u8).unwrap()], "{7}"))
    // the lexer's escapes are the string's: a tab, a quote, U+00B5 as UTF-8
    let n = fmt.write(&mut b, "a\tb\"\u{b5}").unwrap()
    assert(n == 6 && b[1] == 9 && b[3] == 34 && b[4] == 0xC2 && b[5] == 0xB5)
}

#[test]
fn unsigned() {
    var b: [u8; 48] = [0; 48]
    let n = fmt.write(&mut b, "{} {} {} {} {}", 0 as u8, 255 as u8, 65535 as u16, 4294967295 as u32,
        1000 as usize).unwrap()
    assert(str.eq(&b[0..n], "0 255 65535 4294967295 1000"))
}

#[test]
fn signed() {
    var b: [u8; 64] = [0; 64]
    let lo8: i8 = -128
    let lo16: i16 = -32768
    let lo32: i32 = -2147483648
    let hi32: i32 = 2147483647
    let n = fmt.write(&mut b, "{} {} {} {} {} {}", lo8, 127 as i8, lo16, lo32, hi32, -1 as isize).unwrap()
    assert(str.eq(&b[0..n], "-128 127 -32768 -2147483648 2147483647 -1"))
}

#[test]
fn sixty_four_bits() {
    var b: [u8; 64] = [0; 64]
    let lo: i64 = -9223372036854775808
    let n = fmt.write(&mut b, "{} {} {}", 18446744073709551615 as u64, lo, 10000000000 as i64).unwrap()
    assert(str.eq(&b[0..n], "18446744073709551615 -9223372036854775808 10000000000"))
}

#[test]
fn booleans() {
    var b: [u8; 16] = [0; 16]
    let n = fmt.write(&mut b, "{}/{}", true, 1 > 2).unwrap()
    assert(str.eq(&b[0..n], "true/false"))
}

// A q<I,F> prints as the log's decoder prints one (§6): raw / 2^F to the
// fewest decimals d with 10^d >= 2^F, rounded half up.
#[test]
fn fixed_point() {
    var b: [u8; 64] = [0; 64]
    let t: q<8, 8> = 21.5
    let cold: q<8, 8> = -10.25
    let lo: q<8, 8> = -127.5
    var n = fmt.write(&mut b, "{} {} {}", t, cold, lo).unwrap()
    assert(str.eq(&b[0..n], "21.500 -10.250 -127.500"))
    // one step, 1/256 = 0.00390625, and the last below one, 255/256 = 0.99609375
    let step: q<8, 8> = 0.00390625
    let most: q<8, 8> = 0.99609375
    n = fmt.write(&mut b, "{} {}", step, most).unwrap()
    assert(str.eq(&b[0..n], "0.004 0.996"))
    // seven fraction bits: three decimals; twelve: four; sixteen: five
    let half: q<1, 7> = 0.5
    let one: q<1, 7> = -0.25
    let w: q<4, 12> = 1.0625
    let pi: q<16, 16> = 3.14159     // 205887 / 65536 = 3.141586...
    let neg: q<16, 16> = -0.5
    n = fmt.write(&mut b, "{} {} {} {} {}", half, one, w, pi, neg).unwrap()
    assert(str.eq(&b[0..n], "0.500 -0.250 1.0625 3.14159 -0.50000"))
}

// 819 / 4096 = 0.199951171875: four decimals are 1999 and the rest rounds
// up, a carry through three nines.
#[test]
fn fixed_point_rounding_carries() {
    var b: [u8; 16] = [0; 16]
    let x: q<4, 12> = 0.2
    let n = fmt.write(&mut b, "{}", x).unwrap()
    assert(str.eq(&b[0..n], "0.2000"))
}

const NODE: [u8; 7] = "c6-roof"

#[test]
fn strings() {
    var b: [u8; 48] = [0; 48]
    let name: [u8; ..8] = "abc"
    let four: [u8; 4] = "wxyz"
    let part = &four[1..3]
    let n = fmt.write(&mut b, "{}|{}|{}|{}|{}|{}", "lit", name, four, part, NODE, "").unwrap()
    assert(str.eq(&b[0..n], "lit|abc|wxyz|xy|c6-roof|"))
}

// The text does not fit: the buffer holds its first bytes, and the error
// says how long all of it is. Nothing past the buffer is written.
#[test]
fn a_full_buffer_is_a_result() {
    var b: [u8; 8] = [0; 8]
    b[4] = 0xEE
    match fmt.write(&mut b[0..4], "{}", 123456 as u32) {
        Ok(_) => assert(false),
        Err(full) => assert(full.needed == 6),
    }
    assert(str.eq(&b[0..4], "1234") && b[4] == 0xEE)
    assert(fmt.write(&mut b[0..4], "{}{}", 12 as u8, "34").unwrap() == 4)   // it fits exactly
    assert(fmt.write(&mut b[0..0], "").unwrap() == 0)
    match fmt.write(&mut b[0..0], "x{}", true) {
        Ok(_) => assert(false),
        Err(full) => assert(full.needed == 5),
    }
}

#[test]
fn a_text_by_value() {
    let t: fmt.Text<12> = fmt.text("seq {}", 1234 as u16)
    assert(!t.full && str.eq(t.bytes(), "seq 1234"))
    let cut: fmt.Text<4> = fmt.text("seq {}", 1234 as u16)
    assert(cut.full && str.eq(cut.bytes(), "seq "))
    let exact = fmt.text(n = 3, "{}", 255 as u8)
    assert(!exact.full && str.eq(exact.bytes(), "255"))
}

// The arguments are evaluated once each, in order.
static var CALLS: u8 = 0

fn next() -> u8 {
    CALLS += 1
    CALLS
}

#[test]
fn arguments_once_and_in_order() {
    var b: [u8; 8] = [0; 8]
    let n = fmt.write(&mut b, "{}{}{}", next(), next(), next()).unwrap()
    assert(str.eq(&b[0..n], "123") && CALLS == 3)
}
