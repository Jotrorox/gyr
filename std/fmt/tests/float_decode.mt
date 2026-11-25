// std.fmt.ryu (shortest round-trip IEEE-754 decimal formatting; the vectors
// are test/fmt_host/float_vectors.txt's) and std.fmt.decode (the deferred-log
// stream decoder, matching src/fmt.c), Phase 4 task 78.
use std.fmt.ryu
use std.fmt.decode
use std.str

fn check_f64(bits: u64, expected: &[u8]) {
    var buf: [u8; 40] = [0; 40]
    let n = ryu.format_f64_bits(bits, &mut buf)
    assert(n == expected.len())
    assert(str.eq(&buf[0..n], expected))
}

fn check_f32(bits: u32, expected: &[u8]) {
    var buf: [u8; 40] = [0; 40]
    let n = ryu.format_f32_bits(bits, &mut buf)
    assert(n == expected.len())
    assert(str.eq(&buf[0..n], expected))
}

#[test]
fn ryu_f64_specials_and_normals() {
    check_f64(0x0000_0000_0000_0000, "0.0")
    check_f64(0x8000_0000_0000_0000, "-0.0")
    check_f64(0x7FF0_0000_0000_0000, "inf")
    check_f64(0xFFF0_0000_0000_0000, "-inf")
    check_f64(0x7FF8_0000_0000_0000, "NaN")
    check_f64(0x3FF0_0000_0000_0000, "1.0")
    check_f64(0xBFF0_0000_0000_0000, "-1.0")
    check_f64(0x3FE0_0000_0000_0000, "0.5")
    check_f64(0x3FB9_9999_9999_999A, "0.1")
    check_f64(0x3FC9_9999_9999_999A, "0.2")
    check_f64(0x3FD3_3333_3333_3333, "0.3")
    check_f64(0x4009_21FB_5444_2D18, "3.141592653589793")
    check_f64(0x405E_C000_0000_0000, "123.0")
    check_f64(0x3F1A_36E2_EB1C_432D, "0.0001")
    check_f64(0x3EE4_F8B5_88E3_68F1, "1e-5")
    check_f64(0x4341_C379_37E0_8000, "1e16")
    check_f64(0x44B5_2D02_C7E1_4AF6, "1e23")
}

#[test]
fn ryu_f64_subnormals_and_extremes() {
    check_f64(0x0000_0000_0000_0001, "5e-324")
    check_f64(0x000F_FFFF_FFFF_FFFF, "2.225073858507201e-308")
    check_f64(0x0010_0000_0000_0000, "2.2250738585072014e-308")
    check_f64(0x7FEF_FFFF_FFFF_FFFF, "1.7976931348623157e308")
}

#[test]
fn ryu_f32_vectors() {
    check_f32(0x0000_0000, "0.0")
    check_f32(0x8000_0000, "-0.0")
    check_f32(0x7F80_0000, "inf")
    check_f32(0xFF80_0000, "-inf")
    check_f32(0x7FC0_0000, "NaN")
    check_f32(0x3F80_0000, "1.0")
    check_f32(0x3DCC_CCCD, "0.1")
    check_f32(0x4049_0FDB, "3.1415927")
    check_f32(0x0000_0001, "1e-45")
    check_f32(0x0080_0000, "1.1754944e-38")
    check_f32(0x7F7F_FFFF, "3.4028235e38")
}

#[test]
fn decode_timestamps_and_records() {
    var out: [u8; 128] = [0; 128]
    // Timestamp formatting matches src/fmt.c fmt_time
    let t1 = decode.format_time(0, &mut out)
    assert(str.eq(&out[0..t1], "0.000000"))
    let t2 = decode.format_time(12345678901, &mut out)
    assert(str.eq(&out[0..t2], "12.345678"))

    // Standard deferred-log record with {}, {:x}, {:X}, {:b}, bool, i16, q<8,8>
    let kinds: [u8; 6] = [
        decode.KIND_U16,
        decode.KIND_U8,
        decode.KIND_U8,
        decode.KIND_BOOL,
        decode.KIND_I16,
        decode.KIND_Q16,
    ]
    let fracs: [u8; 6] = [0, 0, 0, 0, 0, 8]
    // u16=1000 (E8 03), u8=0xAB, u8=5, bool=1, i16=-42 (D6 FF), q<8,8>=21.5 -> 21*256+128 = 5504 (80 15)
    let args: [u8; 9] = [0xE8, 0x03, 0xAB, 5, 1, 0xD6, 0xFF, 0x80, 0x15]
    let n = decode.decode_line(
        "",
        1500000000,
        decode.LEVEL_INFO,
        "t={} h={:x} b={:b} ok={} d={} temp={}C {{}}",
        &kinds,
        &fracs,
        &args,
        &mut out,
    )
    assert(str.eq(&out[0..n], "1.500000 info  t=1000 h=ab b=101 ok=true d=-42 temp=21.500C {}\n"))
}

#[test]
fn decode_inline_typed_placeholders_and_cobs() {
    var out: [u8; 128] = [0; 128]
    let empty: [u8; 0] = []
    // u8=7, i8=-3 (FD), u32=0xCAFE (FE CA 00 00), str len=4 "mote"
    let args: [u8; 12] = [7, 0xFD, 0xFE, 0xCA, 0x00, 0x00, 4, 0, 109, 111, 116, 101]
    let n = decode.decode_record("a={u8} b={i8} x={x} s={s}", &empty, &empty, &args, &mut out)
    assert(str.eq(&out[0..n], "a=7 b=-3 x=cafe s=mote"))

    // Plausibility check for bool resync
    let bkind: [u8; 1] = [decode.KIND_BOOL]
    let ok_b: [u8; 1] = [1]
    let bad_b: [u8; 1] = [2]
    assert(decode.is_plausible(&bkind, &ok_b))
    assert(!decode.is_plausible(&bkind, &bad_b))

    // COBS + CRC-8/SMBUS frame decode
    let payload_and_crc: [u8; 4] = [0x11, 0x00, 0x22, decode.crc8(&[0x11, 0x00, 0x22])]
    // COBS encode [0x11, 0x00, 0x22, crc]:
    // code=2, 0x11, code=3, 0x22, crc
    let cobs: [u8; 5] = [2, 0x11, 3, 0x22, payload_and_crc[3]]
    var dec: [u8; 16] = [0; 16]
    let dlen = decode.decode_cobs_frame(&cobs, &mut dec).unwrap_or(99)
    assert(dlen == 3)
    assert(dec[0] == 0x11 && dec[1] == 0x00 && dec[2] == 0x22)
    // Corrupt CRC fails
    let bad_cobs: [u8; 5] = [2, 0x11, 3, 0x22, payload_and_crc[3] ^ 1]
    assert(decode.decode_cobs_frame(&bad_cobs, &mut dec).is_none())
}
