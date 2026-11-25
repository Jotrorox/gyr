// UTF-8 validation, decoding/encoding, comparison, search and split tests
// for std.str on embedded targets (ATmega328P & RP2040).
use str

#[test]
fn utf8_validation_and_codec() {
    let valid: [u8; 10] = [0x41, 0xC3, 0xA9, 0xE2, 0x82, 0xAC, 0xF0, 0x9F, 0x98, 0x80]
    assert(str.is_valid_utf8(&valid))
    assert(str.char_count(&valid).unwrap_or(0) == 4)

    let overlong: [u8; 2] = [0xC0, 0xAF]
    let surrogate: [u8; 3] = [0xED, 0xA0, 0x80]
    let out_of_range: [u8; 4] = [0xF4, 0x90, 0x80, 0x80]
    assert(!str.is_valid_utf8(&overlong))
    assert(!str.is_valid_utf8(&surrogate))
    assert(!str.is_valid_utf8(&out_of_range))

    var buf: [u8; 4] = [0; 4]
    let n = str.encode_char(0x20AC, &mut buf).unwrap_or(0)
    assert(n == 3)
    match str.decode_char(&buf[0..n]) {
        Some((cp, step)) => {
            assert(cp == 0x20AC)
            assert(step == 3)
        }
        None => assert(false),
    }
}

#[test]
fn search_split_and_case() {
    assert(str.cmp_i8("alpha", "beta") == -1)
    assert(str.contains("hello world", "world"))
    assert(str.rfind_byte("a/b/c", 47).unwrap_or(99) == 3)
    assert(str.eq_ignore_ascii_case("Mote", "mOTE"))
    var pair: [u8; 7] = "foo=bar"
    match str.split_once(&pair, 61) {
        Some((k, v)) => {
            assert(str.eq(k, "foo"))
            assert(str.eq(v, "bar"))
        }
        None => assert(false),
    }
}
