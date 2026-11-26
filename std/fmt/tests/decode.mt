// fmt.decode under mote test (docs/fmt.md §10): the decoder mote links,
// driven from Mote as src/fmt.c's bridge drives it: a table of one site as
// §10.2's bytes, a record, noise before it, a frame stream.
use fmt.decode
use str

// u32 1, offset 8, then info, two arguments (u16, bool), fractions 0 0,
// the format "t={} ok={}" (10 bytes)
const TABLE: [u8; 26] = [
    1, 0, 0, 0, 8, 0, 0, 0, 2, 2, 1, 8, 0, 0, 10, 0, 116, 61, 123, 125, 32, 111, 107, 61, 123, 125,
]

#[test]
fn a_record_after_noise() {
    let t: [u8; 26] = TABLE   // in RAM: one instance of the decoder
    var d = decode.new()
    decode.start(&mut d, "> ", false)
    var out: [u8; 256] = [0; 256]
    var text: [u8; >..] = []
    // a noise byte, then ID 1, 1234 (0x04D2), true
    let bytes: [u8; 6] = [0xEE, 1, 0, 0xD2, 0x04, 1]
    var k: usize = 0
    while k < 6 {
        let n = decode.feed(&mut d, &t, bytes[k], (k as u64) * 1000000000, &mut out)
        str.push_bytes(&mut text, &out[0..n])
        k += 1
    }
    let n = decode.finish(&mut d, &t, 9000000000, &mut out)
    str.push_bytes(&mut text, &out[0..n])
    assert(str.eq(&text, "> 0.000000 ?     skipped 1 byte that starts no record\n> 1.000000 info  t=1234 ok=true\n"))
    assert(d.records == 1 && d.dropped == 1)
}

#[test]
fn a_record_cut_short() {
    let t: [u8; 26] = TABLE   // in RAM: one instance of the decoder
    var d = decode.new()
    decode.start(&mut d, "", false)
    var out: [u8; 128] = [0; 128]
    let _ = decode.feed(&mut d, &t, 1, 0, &mut out)
    let _ = decode.feed(&mut d, &t, 0, 0, &mut out)
    let _ = decode.feed(&mut d, &t, 7, 0, &mut out)
    let n = decode.finish(&mut d, &t, 2500000, &mut out)
    assert(str.eq(&out[0..n], "0.002500 ?     record 1 cut short: 3 of its 5 bytes came\n"))
}

#[test]
fn frames() {
    let t: [u8; 26] = TABLE   // in RAM: one instance of the decoder
    var d = decode.new()
    decode.start(&mut d, "", true)
    var out: [u8; 128] = [0; 128]
    var text: [u8; >..] = []
    // 0x11 0x00 0x22 and its CRC, COBS-encoded, then a zero; then a lone zero
    let crc = decode.crc8(&[0x11, 0x00, 0x22])
    let bytes: [u8; 7] = [2, 0x11, 3, 0x22, crc, 0, 0]
    var k: usize = 0
    while k < 7 {
        let n = decode.feed(&mut d, &t, bytes[k], 0, &mut out)
        str.push_bytes(&mut text, &out[0..n])
        k += 1
    }
    assert(str.eq(&text, "0.000000 frame 3 bytes: 11 00 22\n0.000000 ?     frame dropped (0 bytes): a lone zero\n"))
}
