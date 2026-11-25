// mote: test
// std.str's string suite (Phase 4 task 78): UTF-8 validation, decoding and
// encoding, comparison, search, split, trim, ASCII predicates, parsers and
// builders, 60+ assertions across valid, invalid, overlong, surrogate and
// 4-byte UTF-8.
use std.str

#[test]
fn utf8_valid_sequences() {
    // 1. Empty string
    assert(str.is_valid_utf8(""))
    assert(str.char_count("").unwrap_or(99) == 0)
    // 2. Pure ASCII
    assert(str.is_valid_utf8("hello world!"))
    assert(str.char_count("hello world!").unwrap_or(0) == 12)
    // 3. 1-byte boundaries: U+0000 and U+007F
    let b1: [u8; 2] = [0x00, 0x7F]
    assert(str.is_valid_utf8(&b1))
    assert(str.char_count(&b1).unwrap_or(0) == 2)
    // 4. 2-byte boundaries: U+0080 (C2 80) and U+07FF (DF BF)
    let b2: [u8; 4] = [0xC2, 0x80, 0xDF, 0xBF]
    assert(str.is_valid_utf8(&b2))
    assert(str.char_count(&b2).unwrap_or(0) == 2)
    // 5. 3-byte boundaries: U+0800 (E0 A0 80), U+D7FF (ED 9F BF), U+E000 (EE 80 80), U+FFFF (EF BF BF)
    let b3a: [u8; 6] = [0xE0, 0xA0, 0x80, 0xED, 0x9F, 0xBF]
    let b3b: [u8; 6] = [0xEE, 0x80, 0x80, 0xEF, 0xBF, 0xBF]
    assert(str.is_valid_utf8(&b3a))
    assert(str.is_valid_utf8(&b3b))
    assert(str.char_count(&b3a).unwrap_or(0) == 2)
    assert(str.char_count(&b3b).unwrap_or(0) == 2)
    // 6. 4-byte boundaries: U+10000 (F0 90 80 80) and U+10FFFF (F4 8F BF BF)
    let b4: [u8; 8] = [0xF0, 0x90, 0x80, 0x80, 0xF4, 0x8F, 0xBF, 0xBF]
    assert(str.is_valid_utf8(&b4))
    assert(str.char_count(&b4).unwrap_or(0) == 2)
    // 7. Mixed 1/2/3/4-byte UTF-8: "A" + U+00E9 (é) + U+20AC (€) + U+1F600 (😀)
    let mixed: [u8; 10] = [0x41, 0xC3, 0xA9, 0xE2, 0x82, 0xAC, 0xF0, 0x9F, 0x98, 0x80]
    assert(str.is_valid_utf8(&mixed))
    assert(str.char_count(&mixed).unwrap_or(0) == 4)
}

#[test]
fn utf8_invalid_overlong_surrogate_and_truncated() {
    // Lone continuation bytes
    let cont1: [u8; 1] = [0x80]
    let cont2: [u8; 1] = [0xBF]
    assert(!str.is_valid_utf8(&cont1))
    assert(!str.is_valid_utf8(&cont2))
    assert(str.char_count(&cont1).is_none())

    // Overlong 2-byte leads: C0, C1
    let ov2a: [u8; 2] = [0xC0, 0x80]
    let ov2b: [u8; 2] = [0xC1, 0xBF]
    assert(!str.is_valid_utf8(&ov2a))
    assert(!str.is_valid_utf8(&ov2b))

    // Overlong 3-byte: E0 80 80, E0 9F BF
    let ov3a: [u8; 3] = [0xE0, 0x80, 0x80]
    let ov3b: [u8; 3] = [0xE0, 0x9F, 0xBF]
    assert(!str.is_valid_utf8(&ov3a))
    assert(!str.is_valid_utf8(&ov3b))

    // Overlong 4-byte: F0 80 80 80, F0 8F BF BF
    let ov4a: [u8; 4] = [0xF0, 0x80, 0x80, 0x80]
    let ov4b: [u8; 4] = [0xF0, 0x8F, 0xBF, 0xBF]
    assert(!str.is_valid_utf8(&ov4a))
    assert(!str.is_valid_utf8(&ov4b))

    // UTF-16 surrogates: U+D800 (ED A0 80), U+DFFF (ED BF BF)
    let sur1: [u8; 3] = [0xED, 0xA0, 0x80]
    let sur2: [u8; 3] = [0xED, 0xBF, 0xBF]
    assert(!str.is_valid_utf8(&sur1))
    assert(!str.is_valid_utf8(&sur2))

    // Above U+10FFFF: U+110000 (F4 90 80 80), F5 80 80 80, FE, FF
    let oob1: [u8; 4] = [0xF4, 0x90, 0x80, 0x80]
    let oob2: [u8; 4] = [0xF5, 0x80, 0x80, 0x80]
    let oob3: [u8; 1] = [0xFE]
    let oob4: [u8; 1] = [0xFF]
    assert(!str.is_valid_utf8(&oob1))
    assert(!str.is_valid_utf8(&oob2))
    assert(!str.is_valid_utf8(&oob3))
    assert(!str.is_valid_utf8(&oob4))

    // Truncated sequences
    let tr2: [u8; 1] = [0xC3]
    let tr3: [u8; 2] = [0xE2, 0x82]
    let tr4: [u8; 3] = [0xF0, 0x9F, 0x98]
    assert(!str.is_valid_utf8(&tr2))
    assert(!str.is_valid_utf8(&tr3))
    assert(!str.is_valid_utf8(&tr4))

    // Bad continuation byte
    let badc: [u8; 2] = [0xC3, 0x20]
    assert(!str.is_valid_utf8(&badc))
}

#[test]
fn utf8_decode_and_encode_roundtrip() {
    let cps: [u32; 8] = [0x00, 0x41, 0x7F, 0x80, 0x00E9, 0x07FF, 0x20AC, 0x1F600]
    let lens: [usize; 8] = [1, 1, 1, 2, 2, 2, 3, 4]
    var buf: [u8; 4] = [0; 4]
    for i in 0..8 {
        let n = str.encode_char(cps[i], &mut buf).unwrap_or(0)
        assert(n == lens[i])
        assert(str.utf8_char_len(buf[0]) == lens[i])
        match str.decode_char(&buf[0..n]) {
            Some((cp, step)) => {
                assert(cp == cps[i])
                assert(step == lens[i])
            }
            None => assert(false),
        }
    }
    // Max scalar U+10FFFF
    let nmax = str.encode_char(0x10FFFF, &mut buf).unwrap_or(0)
    assert(nmax == 4)
    match str.decode_char(&buf[0..4]) {
        Some((cp, step)) => {
            assert(cp == 0x10FFFF)
            assert(step == 4)
        }
        None => assert(false),
    }
    // Invalid scalar values rejected by encode_char
    assert(str.encode_char(0xD800, &mut buf).is_none())
    assert(str.encode_char(0xDFFF, &mut buf).is_none())
    assert(str.encode_char(0x110000, &mut buf).is_none())
    // Buffer too small rejected
    var small: [u8; 2] = [0; 2]
    assert(str.encode_char(0x20AC, &mut small).is_none())
    // Lead length for invalid bytes is 0
    assert(str.utf8_char_len(0x80) == 0)
    assert(str.utf8_char_len(0xC0) == 0)
    assert(str.utf8_char_len(0xF5) == 0)
}

#[test]
fn comparison_search_split_and_trim() {
    // cmp & cmp_i8
    assert(str.cmp_i8("abc", "abc") == 0)
    assert(str.cmp_i8("abc", "abd") == -1)
    assert(str.cmp_i8("abd", "abc") == 1)
    assert(str.cmp_i8("ab", "abc") == -1)
    assert(str.cmp_i8("abc", "ab") == 1)
    assert(str.cmp_i8("", "") == 0)
    match str.cmp("a", "b") {
        str.Ordering.Less => assert(true),
        _ => assert(false),
    }

    // find_byte, rfind_byte, find_bytes, rfind_bytes, contains
    let s = "abracadabra"
    assert(str.find_byte(s, 97).unwrap_or(99) == 0)
    assert(str.rfind_byte(s, 97).unwrap_or(99) == 10)
    assert(str.rfind_byte(s, 122).is_none())
    assert(str.find_bytes(s, "abra").unwrap_or(99) == 0)
    assert(str.rfind_bytes(s, "abra").unwrap_or(99) == 7)
    assert(str.find_bytes(s, "cada").unwrap_or(99) == 4)
    assert(str.find_bytes(s, "xyz").is_none())
    assert(str.find_bytes(s, "").unwrap_or(99) == 0)
    assert(str.rfind_bytes(s, "").unwrap_or(99) == 11)
    assert(str.contains(s, "bra"))
    assert(!str.contains(s, "zzz"))
    assert(str.contains_byte(s, 100))
    assert(!str.contains_byte(s, 120))

    // split_once & split_once_bytes (RAM buffers)
    var kv: [u8; 13] = "key=val=extra"
    match str.split_once(&kv, 61) {
        Some((k, v)) => {
            assert(str.eq(k, "key"))
            assert(str.eq(v, "val=extra"))
        }
        None => assert(false),
    }
    var nosep: [u8; 5] = "nosep"
    assert(str.split_once(&nosep, 61).is_none())
    var hdr: [u8; 17] = "host: example.com"
    match str.split_once_bytes(&hdr, ": ") {
        Some((h, v)) => {
            assert(str.eq(h, "host"))
            assert(str.eq(v, "example.com"))
        }
        None => assert(false),
    }

    // trim_start, trim_end, strip_prefix, strip_suffix
    assert(str.eq(str.trim_start(" \t\r\nhi "), "hi "))
    assert(str.eq(str.trim_end(" hi\r\n\t "), " hi"))
    assert(str.eq(str.trim(" \thi\n "), "hi"))
    var url1: [u8; 16] = "https://mote.dev"
    var url2: [u8; 15] = "http://mote.dev"
    match str.strip_prefix(&url1, "https://") {
        Some(rest) => assert(str.eq(rest, "mote.dev")),
        None => assert(false),
    }
    assert(str.strip_prefix(&url2, "https://").is_none())
    var fn1: [u8; 7] = "main.mt"
    var fn2: [u8; 6] = "main.c"
    match str.strip_suffix(&fn1, ".mt") {
        Some(stem) => assert(str.eq(stem, "main")),
        None => assert(false),
    }
    assert(str.strip_suffix(&fn2, ".mt").is_none())
}

#[test]
fn ascii_builders_and_parsers() {
    assert(str.is_ascii("Hello 123!"))
    let non_ascii: [u8; 2] = [0xC3, 0xA9]
    assert(!str.is_ascii(&non_ascii))
    assert(str.is_ascii_digit(53))
    assert(!str.is_ascii_digit(65))
    assert(str.is_ascii_hex_digit(70))
    assert(str.is_ascii_hex_digit(102))
    assert(!str.is_ascii_hex_digit(103))
    assert(str.is_ascii_alpha(65))
    assert(str.is_ascii_alpha(122))
    assert(str.is_ascii_alnum(57))
    assert(str.is_ascii_upper(90))
    assert(str.is_ascii_lower(97))
    assert(str.to_ascii_lower_byte(65) == 97)
    assert(str.to_ascii_upper_byte(122) == 90)
    assert(str.eq_ignore_ascii_case("Content-Type", "content-type"))
    assert(!str.eq_ignore_ascii_case("Content-Type", "content-len!"))

    // Builders over [u8; >..]
    var buf: [u8; >..] = []
    str.push_ascii_lower(&mut buf, "HeLLo")
    buf.push(32)
    str.push_ascii_upper(&mut buf, "mote")
    assert(str.eq(&buf, "hello MOTE"))

    var ubuf: [u8; >..] = []
    assert(str.push_char(&mut ubuf, 0x41))
    assert(str.push_char(&mut ubuf, 0x00E9))
    assert(str.push_char(&mut ubuf, 0x20AC))
    assert(str.push_char(&mut ubuf, 0x1F600))
    assert(!str.push_char(&mut ubuf, 0xD800))
    assert(str.is_valid_utf8(&ubuf))
    assert(str.char_count(&ubuf).unwrap_or(0) == 4)

    var nbuf: [u8; >..] = []
    str.push_join(&mut nbuf, "a", "::", "b")
    nbuf.push(32)
    str.push_i64(&mut nbuf, -1000000000000)
    nbuf.push(32)
    str.push_u64(&mut nbuf, 18446744073709551615)
    assert(str.eq(&nbuf, "a::b -1000000000000 18446744073709551615"))

    // Parsers
    assert(str.parse_i32("-2147483648").unwrap_or(0) == -2147483648)
    assert(str.parse_i32("+42").unwrap_or(0) == 42)
    assert(str.parse_i32("2147483648").is_none())
    assert(str.parse_u64("18446744073709551615").unwrap_or(0) == 18446744073709551615)
    assert(str.parse_u64("18446744073709551616").is_none())
    assert(str.parse_hex_u32("deadBEEF").unwrap_or(0) == 0xDEADBEEF)
    assert(str.parse_hex_u32("0x10").is_none())
}
