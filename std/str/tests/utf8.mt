// str.utf8 under `mote test` (docs/stacks.md §8.4): RFC 3629's valid and
// invalid sequences, scalar values in and out, and the Chars cursor.
use str
use str.utf8

#[test]
fn ascii_is_one_byte() {
    match utf8.decode("A") {
        Some((cp, n)) => assert(cp == 65 && n == 1),
        None => assert(false),
    }
    assert(utf8.len_of(0x7F) == 1)
}

#[test]
fn two_three_and_four_byte_sequences() {
    let s: [u8; 9] = [0xC3, 0xA9, 0xE2, 0x82, 0xAC, 0xF0, 0x9F, 0x98, 0x80]
    match utf8.decode(&s) {
        Some((cp, n)) => assert(cp == 0xE9 && n == 2),
        None => assert(false),
    }
    match utf8.decode(&s[2..9]) {
        Some((cp, n)) => assert(cp == 0x20AC && n == 3),
        None => assert(false),
    }
    match utf8.decode(&s[5..9]) {
        Some((cp, n)) => assert(cp == 0x1F600 && n == 4),
        None => assert(false),
    }
}

#[test]
fn the_boundaries_of_each_length() {
    let a: [u8; 2] = [0xC2, 0x80]               // U+0080
    let b: [u8; 2] = [0xDF, 0xBF]               // U+07FF
    let c: [u8; 3] = [0xE0, 0xA0, 0x80]         // U+0800
    let d: [u8; 3] = [0xEF, 0xBF, 0xBF]         // U+FFFF
    let e: [u8; 4] = [0xF0, 0x90, 0x80, 0x80]   // U+10000
    let f: [u8; 4] = [0xF4, 0x8F, 0xBF, 0xBF]   // U+10FFFF
    assert(utf8.decode(&a).unwrap_or((0, 0)).0 == 0x80)
    assert(utf8.decode(&b).unwrap_or((0, 0)).0 == 0x7FF)
    assert(utf8.decode(&c).unwrap_or((0, 0)).0 == 0x800)
    assert(utf8.decode(&d).unwrap_or((0, 0)).0 == 0xFFFF)
    assert(utf8.decode(&e).unwrap_or((0, 0)).0 == 0x10000)
    assert(utf8.decode(&f).unwrap_or((0, 0)).0 == 0x10FFFF)
}

#[test]
fn overlong_forms_are_refused() {
    let a: [u8; 2] = [0xC0, 0xAF]
    let b: [u8; 2] = [0xC1, 0xBF]
    let c: [u8; 3] = [0xE0, 0x9F, 0xBF]
    let d: [u8; 4] = [0xF0, 0x8F, 0xBF, 0xBF]
    assert(utf8.decode(&a).is_none())
    assert(utf8.decode(&b).is_none())
    assert(utf8.decode(&c).is_none())
    assert(utf8.decode(&d).is_none())
}

#[test]
fn surrogates_and_values_past_10ffff_are_refused() {
    let lo: [u8; 3] = [0xED, 0xA0, 0x80]       // U+D800
    let hi: [u8; 3] = [0xED, 0xBF, 0xBF]       // U+DFFF
    let ok: [u8; 3] = [0xED, 0x9F, 0xBF]       // U+D7FF
    let big: [u8; 4] = [0xF4, 0x90, 0x80, 0x80]
    let lead: [u8; 4] = [0xF5, 0x80, 0x80, 0x80]
    assert(utf8.decode(&lo).is_none())
    assert(utf8.decode(&hi).is_none())
    assert(utf8.decode(&ok).unwrap_or((0, 0)).0 == 0xD7FF)
    assert(utf8.decode(&big).is_none())
    assert(utf8.decode(&lead).is_none())
}

#[test]
fn cut_short_and_stray_continuations() {
    let cut: [u8; 2] = [0xE2, 0x82]
    let stray: [u8; 1] = [0x80]
    let broken: [u8; 3] = [0xE2, 0x28, 0xA1]
    assert(utf8.decode(&cut).is_none())
    assert(utf8.decode(&stray).is_none())
    assert(utf8.decode(&broken).is_none())
    assert(utf8.decode("").is_none())
}

#[test]
fn valid_and_valid_up_to() {
    let s: [u8; 6] = [0x41, 0xC3, 0xA9, 0x42, 0xFF, 0x43]
    assert(!utf8.valid(&s))
    assert(utf8.valid_up_to(&s) == 4)
    assert(utf8.valid(&s[0..4]))
    assert(utf8.valid(""))
}

#[test]
fn count_scalar_values() {
    let s: [u8; 10] = [0x41, 0xC3, 0xA9, 0xE2, 0x82, 0xAC, 0xF0, 0x9F, 0x98, 0x80]
    assert(utf8.count(&s).unwrap_or(0) == 4)
    assert(utf8.count("").unwrap_or(9) == 0)
    let bad: [u8; 2] = [0x41, 0xC0]
    assert(utf8.count(&bad).is_none())
}

#[test]
fn index_of_the_kth_value() {
    let s: [u8; 6] = [0x61, 0xC3, 0xA9, 0xE2, 0x82, 0xAC]
    assert(utf8.index(&s, 0).unwrap_or(99) == 0)
    assert(utf8.index(&s, 2).unwrap_or(99) == 3)
    assert(utf8.index(&s, 3).unwrap_or(99) == 6)
    assert(utf8.index(&s, 4).is_none())
}

#[test]
fn width_of_each_value() {
    assert(utf8.width(0x7F) == 1)
    assert(utf8.width(0x80) == 2)
    assert(utf8.width(0xFFFF) == 3)
    assert(utf8.width(0x10FFFF) == 4)
    assert(utf8.width(0xD800) == 0)
    assert(utf8.width(0x110000) == 0)
}

#[test]
fn encode_and_decode_again() {
    var buf: [u8; 4] = [0; 4]
    let cps: [u32; 7] = [0, 0x7F, 0x80, 0x7FF, 0xFFFD, 0x1F600, 0x10FFFF]
    for cp in cps {
        let n = utf8.encode(cp, &mut buf).unwrap_or(0)
        assert(n == utf8.width(cp))
        match utf8.decode(&buf[0..n]) {
            Some((back, m)) => assert(back == cp && m == n),
            None => assert(false),
        }
    }
}

#[test]
fn encode_refuses() {
    var buf: [u8; 4] = [0; 4]
    var two: [u8; 2] = [0; 2]
    assert(utf8.encode(0xDFFF, &mut buf).is_none())
    assert(utf8.encode(0x110000, &mut buf).is_none())
    assert(utf8.encode(0x20AC, &mut two).is_none())
}

#[test]
fn push_builds_text() {
    var b: [u8; >..] = "t = 21"
    assert(utf8.push(&mut b, 0xB0))
    assert(utf8.push(&mut b, 67))
    assert(!utf8.push(&mut b, 0xD800))
    let want: [u8; 9] = [0x74, 0x20, 0x3D, 0x20, 0x32, 0x31, 0xC2, 0xB0, 0x43]
    assert(str.eq(&b, &want))
}

#[test]
fn chars_walks_every_value() {
    let s: [u8; 6] = [0x61, 0xC3, 0xA9, 0xE2, 0x82, 0xAC]
    var it = utf8.chars(&s)
    assert(it.next().unwrap_or(0) == 0x61)
    assert(it.offset() == 1)
    assert(it.next().unwrap_or(0) == 0xE9)
    assert(it.next().unwrap_or(0) == 0x20AC)
    assert(it.next().is_none())
    assert(it.offset() == 6)
}

#[test]
fn chars_replaces_bad_bytes() {
    let s: [u8; 5] = [0x61, 0xFF, 0xE2, 0x82, 0x62]
    var it = utf8.chars(&s)
    var out: [u32; 5] = [0; 5]
    var n: usize = 0
    while let Some(c) = it.next() {
        out[n] = c
        n += 1
    }
    // 0xFF alone, then E2 82 cut short by 'b': each bad byte one U+FFFD
    assert(n == 5)
    assert(out[0] == 0x61 && out[1] == 0xFFFD && out[2] == 0xFFFD && out[3] == 0xFFFD)
    assert(out[4] == 0x62)
}

#[test]
fn chars_of_nothing() {
    let v1: [u8; 0] = ""
    var it = utf8.chars(&v1)
    assert(it.next().is_none())
}

#[test]
fn lowering_utf8_text_leaves_other_values() {
    var b: [u8; >..] = []
    str.push_lower(&mut b, "ÉCOLE Été")   // only the ASCII letters change
    let s = &b
    assert(utf8.valid(s))
    assert(utf8.count(s).unwrap_or(0) == 9)
    assert(str.starts_with(s, "É"))
    assert(str.ends_with(s, "té"))
}

#[test]
fn split_utf8_text_on_ascii() {
    let v2: [u8; 14] = "grün,blå,红"
    var it = str.split(&v2, 44)
    var total: usize = 0
    while let Some(p) = it.next() {
        assert(utf8.valid(p))
        total += utf8.count(p).unwrap_or(0)
    }
    assert(total == 4 + 3 + 1)
}

#[test]
fn find_a_multibyte_needle() {
    assert(str.find_str("a → b", "→").unwrap_or(99) == 2)
    assert(utf8.index("a → b", 3).unwrap_or(99) == 5)
}
