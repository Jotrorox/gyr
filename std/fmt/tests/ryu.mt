// fmt.ryu on bit patterns under mote test (docs/fmt.md §11): the shortest
// decimals and their text, in the simulator on a part without a float in
// hardware; the 10 000-value tables run natively (test/fmt/ryu/run.sh).
use fmt.ryu
use str

fn is64(bits: u64, want: &[u8]) -> bool {
    var buf: [u8; 32] = [0; 32]
    let n = ryu.format64(bits, &mut buf)
    str.eq(&buf[0..n], want)
}

fn is32(bits: u32, want: &[u8]) -> bool {
    var buf: [u8; 24] = [0; 24]
    let n = ryu.format32(bits, &mut buf)
    str.eq(&buf[0..n], want)
}

#[test]
fn doubles_special_and_simple() {
    assert(is64(0x0000_0000_0000_0000, "0.0"))
    assert(is64(0x8000_0000_0000_0000, "-0.0"))
    assert(is64(0x7FF0_0000_0000_0000, "inf"))
    assert(is64(0xFFF0_0000_0000_0000, "-inf"))
    assert(is64(0x7FF8_0000_0000_0001, "NaN"))
    assert(is64(0x3FF0_0000_0000_0000, "1.0"))
    assert(is64(0xBFE0_0000_0000_0000, "-0.5"))
    assert(is64(0x405E_C000_0000_0000, "123.0"))
}

#[test]
fn doubles_that_binary_cannot_hold() {
    assert(is64(0x3FB9_9999_9999_999A, "0.1"))
    assert(is64(0x3FD3_3333_3333_3333, "0.3"))
    assert(is64(0x3FD5_5555_5555_5555, "0.3333333333333333"))
    assert(is64(0x4009_21FB_5444_2D18, "3.141592653589793"))
}

#[test]
fn doubles_at_the_layout_s_edges() {
    assert(is64(0x3F1A_36E2_EB1C_432D, "0.0001"))
    assert(is64(0x3EE4_F8B5_88E3_68F1, "1e-5"))
    assert(is64(0x4341_C379_37E0_8000, "1e16"))
    assert(is64(0x4341_C379_37E0_7FFF, "9999999999999998.0"))
    assert(is64(0x44B5_2D02_C7E1_4AF6, "1e23"))
}

#[test]
fn doubles_at_the_range_s_ends() {
    assert(is64(0x0000_0000_0000_0001, "5e-324"))
    assert(is64(0x000F_FFFF_FFFF_FFFF, "2.225073858507201e-308"))
    assert(is64(0x0010_0000_0000_0000, "2.2250738585072014e-308"))
    assert(is64(0x7FEF_FFFF_FFFF_FFFF, "1.7976931348623157e308"))
}

#[test]
fn decimals_of_doubles() {
    let d = ryu.d2d(0x3FB9_9999_9999_999A)
    assert(d.digits == 1 && d.exp == -1 && !d.neg)
    let m = ryu.d2d(0xC08F_4000_0000_0000)   // -1000.0
    assert(m.digits == 1 && m.exp == 3 && m.neg)
}

#[test]
fn floats() {
    assert(is32(0x0000_0000, "0.0"))
    assert(is32(0x8000_0000, "-0.0"))
    assert(is32(0x7F80_0000, "inf"))
    assert(is32(0x7FC0_0000, "NaN"))
    assert(is32(0x3F80_0000, "1.0"))
    assert(is32(0x3DCC_CCCD, "0.1"))   // not 0.10000000149011612
    assert(is32(0x4049_0FDB, "3.1415927"))
}

#[test]
fn floats_at_the_range_s_ends() {
    assert(is32(0x0000_0001, "1e-45"))
    assert(is32(0x0080_0000, "1.1754944e-38"))
    assert(is32(0x7F7F_FFFF, "3.4028235e38"))
    assert(is32(0x4B80_0000, "16777216.0"))
}

#[test]
fn a_short_buffer_counts_what_it_misses() {
    var buf: [u8; 4] = [0; 4]
    let n = ryu.format64(0x4009_21FB_5444_2D18, &mut buf)
    assert(n == 17)
    assert(str.eq(&buf, "3.14"))
}
