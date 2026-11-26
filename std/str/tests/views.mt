// std.str's views under `mote test` (docs/stacks.md §8.4): comparison,
// search, split, trim, ASCII, numbers and the builders beside them, in the
// simulator and natively on the hosts.
use str

fn same(a: &[u8], b: &[u8]) -> bool { str.eq(a, b) }

// Some(want).
fn is(o: Option<&[u8]>, want: &[u8]) -> bool {
    match o {
        Some(p) => str.eq(p, want),
        None => false,
    }
}

#[test]
fn eq_and_lengths() {
    assert(str.eq("", ""))
    assert(str.eq("abc", "abc"))
    assert(!str.eq("abc", "abd"))
    assert(!str.eq("abc", "ab"))
}

#[test]
fn cmp_orders_by_bytes_then_length() {
    assert(str.less("alpha", "beta"))
    assert(str.less("ab", "abc"))
    assert(!str.less("abc", "ab"))
    assert(!str.less("same", "same"))
    match str.cmp("same", "same") {
        str.Ordering.Equal => {}
        _ => assert(false),
    }
}

#[test]
fn cmp_is_unsigned() {
    let hi: [u8; 1] = [0xC3]
    assert(str.less("z", &hi))
    match str.cmp(&hi, "z") {
        str.Ordering.Greater => {}
        _ => assert(false),
    }
}

#[test]
fn eq_ignore_case() {
    assert(str.eq_ignore_case("Mote", "mOTE"))
    assert(str.eq_ignore_case("", ""))
    assert(!str.eq_ignore_case("Mote", "Moth"))
    assert(!str.eq_ignore_case("[", "{"))   // 0x5B and 0x7B are no letters
}

#[test]
fn starts_and_ends_with() {
    assert(str.starts_with("temperature", "temp"))
    assert(str.starts_with("x", ""))
    assert(!str.starts_with("te", "temp"))
    assert(str.ends_with("main.mt", ".mt"))
    assert(!str.ends_with("main.mt", ".c"))
}

#[test]
fn find_byte_first_and_last() {
    assert(str.find("a/b/c", 47).unwrap_or(99) == 1)
    assert(str.rfind("a/b/c", 47).unwrap_or(99) == 3)
    assert(str.find("abc", 47).is_none())
    assert(str.rfind("", 47).is_none())
}

#[test]
fn find_str_first() {
    assert(str.find_str("hello world", "world").unwrap_or(99) == 6)
    assert(str.find_str("aaab", "ab").unwrap_or(99) == 2)
    assert(str.find_str("abc", "abcd").is_none())
    assert(str.find_str("abc", "").unwrap_or(99) == 0)
}

#[test]
fn rfind_str_last() {
    assert(str.rfind_str("abcabc", "bc").unwrap_or(99) == 4)
    assert(str.rfind_str("abc", "x").is_none())
    assert(str.rfind_str("abc", "").unwrap_or(99) == 3)
}

#[test]
fn contains_and_count() {
    assert(str.contains("hello world", "o w"))
    assert(!str.contains("hello", "hello!"))
    assert(str.count("banana", 97) == 3)
    assert(str.count_str("banana", "ana") == 1)   // not overlapping
    assert(str.count_str("aaaa", "aa") == 2)
    assert(str.count_str("abc", "") == 0)
}

#[test]
fn split_on_a_byte() {
    let v1: [u8; 7] = "a,bc,,d"
    var it = str.split(&v1, 44)
    assert(is(it.next(), "a"))
    assert(is(it.next(), "bc"))
    assert(is(it.next(), ""))
    assert(is(it.next(), "d"))
    assert(it.next().is_none())
}

#[test]
fn split_edges() {
    let v2: [u8; 0] = ""
    var it = str.split(&v2, 44)
    assert(is(it.next(), ""))
    assert(it.next().is_none())
    let v3: [u8; 3] = ",x,"
    var t = str.split(&v3, 44)
    var n: usize = 0
    while let Some(p) = t.next() {
        n += 1
        assert(p.len() <= 1)
    }
    assert(n == 3)
}

#[test]
fn split_on_a_string() {
    let v4: [u8; 14] = "k1 => v1 => v2"
    var it = str.split_str(&v4, " => ")
    assert(is(it.next(), "k1"))
    assert(is(it.next(), "v1"))
    assert(is(it.next(), "v2"))
    assert(it.next().is_none())
}

#[test]
fn split_str_without_the_separator() {
    let v5: [u8; 5] = "plain"
    var it = str.split_str(&v5, "--")
    assert(is(it.next(), "plain"))
    assert(it.next().is_none())
}

#[test]
fn lines_with_both_endings() {
    let v6: [u8; 15] = "one\r\ntwo\nthree\n"
    var it = str.lines(&v6)
    assert(is(it.next(), "one"))
    assert(is(it.next(), "two"))
    assert(is(it.next(), "three"))
    assert(it.next().is_none())
}

#[test]
fn lines_without_a_last_newline() {
    let v7: [u8; 4] = "a\n\nb"
    var it = str.lines(&v7)
    assert(is(it.next(), "a"))
    assert(is(it.next(), ""))
    assert(is(it.next(), "b"))
    assert(it.next().is_none())
}

#[test]
fn fields_between_blanks() {
    let v8: [u8; 25] = "  GET \t/index  HTTP/1.1\r\n"
    var it = str.fields(&v8)
    assert(is(it.next(), "GET"))
    assert(is(it.next(), "/index"))
    assert(is(it.next(), "HTTP/1.1"))
    assert(it.next().is_none())
    let v9: [u8; 3] = " \t "
    var none = str.fields(&v9)
    assert(none.next().is_none())
}

#[test]
fn split_once_first_and_last() {
    let v10: [u8; 11] = "key=value=x"
    match str.split_once(&v10, 61) {
        Some((k, v)) => {
            assert(same(k, "key"))
            assert(same(v, "value=x"))
        }
        None => assert(false),
    }
    let v11: [u8; 12] = "dir/sub/file"
    match str.rsplit_once(&v11, 47) {
        Some((d, f)) => {
            assert(same(d, "dir/sub"))
            assert(same(f, "file"))
        }
        None => assert(false),
    }
    let v12: [u8; 7] = "novalue"
    assert(str.split_once(&v12, 61).is_none())
}

#[test]
fn trim_both_ends() {
    assert(same(str.trim(" \t x y \r\n"), "x y"))
    assert(same(str.trim("   "), ""))
    assert(same(str.trim(""), ""))
}

#[test]
fn trim_one_end() {
    assert(same(str.trim_start("  ab  "), "ab  "))
    assert(same(str.trim_end("  ab  "), "  ab"))
}

#[test]
fn trim_a_byte() {
    assert(same(str.trim_byte("--x-y--", 45), "x-y"))
    assert(same(str.trim_byte("----", 45), ""))
}

#[test]
fn strip_prefix_and_suffix() {
    let v13: [u8; 6] = "v1.2.3"
    assert(is(str.strip_prefix(&v13, "v"), "1.2.3"))
    let v14: [u8; 5] = "1.2.3"
    assert(str.strip_prefix(&v14, "v").is_none())
    let v15: [u8; 7] = "main.mt"
    assert(is(str.strip_suffix(&v15, ".mt"), "main"))
    let v16: [u8; 6] = "main.c"
    assert(str.strip_suffix(&v16, ".mt").is_none())
}

#[test]
fn views_are_parts_of_their_bytes() {
    let s: [u8; 9] = "[ value ]"
    let inner = str.trim(&s[1..8])
    assert(inner.len() == 5)
    assert(str.find(&s, inner[0]).unwrap_or(99) == 2)
}

#[test]
fn ascii_classes() {
    assert(str.is_digit(48) && str.is_digit(57) && !str.is_digit(58))
    assert(str.is_alpha(65) && str.is_alpha(122) && !str.is_alpha(64) && !str.is_alpha(91))
    assert(str.is_alnum(95) == false)
    assert(str.is_hex(102) && str.is_hex(70) && !str.is_hex(103))
    assert(str.is_blank(9) && !str.is_blank(48))
}

#[test]
fn ascii_case() {
    assert(str.lower(65) == 97 && str.lower(97) == 97 && str.lower(48) == 48)
    assert(str.upper(122) == 90 && str.upper(91) == 91)
    assert(str.is_ascii("plain text"))
    let hi: [u8; 2] = [0x41, 0x80]
    assert(!str.is_ascii(&hi))
}

#[test]
fn parse_unsigned() {
    assert(str.parse_u32("0").unwrap_or(9) == 0)
    assert(str.parse_u32("4294967295").unwrap_or(0) == 4294967295)
    assert(str.parse_u32("4294967296").is_none())
    assert(str.parse_u32("-1").is_none())
}

#[test]
fn parse_signed() {
    assert(str.parse_i32("-2147483648").unwrap_or(0) == -2147483648)
    assert(str.parse_i32("+2147483647").unwrap_or(0) == 2147483647)
    assert(str.parse_i32("2147483648").is_none())
    assert(str.parse_i32("-").is_none())
    assert(str.parse_i32("").is_none())
}

#[test]
fn parse_u64_limits() {
    assert(str.parse_u64("18446744073709551615").unwrap_or(0) == 18446744073709551615)
    assert(str.parse_u64("18446744073709551616").is_none())
    assert(str.parse_u64("12x").is_none())
}

#[test]
fn parse_hex_digits() {
    assert(str.parse_hex("DEADbeef").unwrap_or(0) == 0xDEADBEEF)
    assert(str.parse_hex("0").unwrap_or(9) == 0)
    assert(str.parse_hex("123456789").is_none())
    assert(str.parse_hex("g").is_none())
}

#[test]
fn push_64_bit_numbers() {
    var b: [u8; >..] = []
    str.push_u64(&mut b, 18446744073709551615)
    b.push(32)
    str.push_i64(&mut b, -9223372036854775808)
    b.push(32)
    str.push_i64(&mut b, 0)
    assert(same(&b, "18446744073709551615 -9223372036854775808 0"))
}

#[test]
fn push_case() {
    var b: [u8; >..] = []
    str.push_lower(&mut b, "MiXeD 1")
    str.push_upper(&mut b, "|MiXeD")
    assert(same(&b, "mixed 1|MIXED"))
}

#[test]
fn push_replace() {
    var b: [u8; >..] = []
    str.push_replace(&mut b, "a-b--c", "-", "+")
    b.push(124)
    str.push_replace(&mut b, "aaa", "aa", "b")
    b.push(124)
    str.push_replace(&mut b, "none", "x", "yy")
    assert(same(&b, "a+b++c|ba|none"))
}

#[test]
fn builder_grows_past_a_literal() {
    var b: [u8; >..] = "id="
    str.push_u32(&mut b, 42)
    str.push_bytes(&mut b, ", ok")
    assert(b.len() == 9)
    assert(str.ends_with(&b, "ok"))
    assert(str.find_str(&b, "42").unwrap_or(99) == 3)
}

#[test]
fn split_then_parse() {
    let v17: [u8; 9] = "10,20,-30"
    var it = str.split(&v17, 44)
    var sum: i32 = 0
    while let Some(p) = it.next() { sum += str.parse_i32(p).unwrap_or(1000) }
    assert(sum == 0)
}

#[test]
fn rebuild_from_fields() {
    var b: [u8; >..] = []
    let v18: [u8; 14] = "  a  bb   ccc "
    var it = str.fields(&v18)
    var first = true
    while let Some(f) = it.next() {
        if !first { b.push(32) }
        first = false
        str.push_bytes(&mut b, f)
    }
    assert(same(&b, "a bb ccc"))
}

#[test]
fn cmp_with_empty() {
    assert(str.less("", "a"))
    assert(!str.less("a", ""))
    match str.cmp("", "") {
        str.Ordering.Equal => {}
        _ => assert(false),
    }
}

#[test]
fn split_str_at_the_ends() {
    let s: [u8; 8] = "--a--b--"
    var it = str.split_str(&s, "--")
    assert(is(it.next(), ""))
    assert(is(it.next(), "a"))
    assert(is(it.next(), "b"))
    assert(is(it.next(), ""))
    assert(it.next().is_none())
}

#[test]
fn lines_of_blank_lines() {
    let s: [u8; 4] = "\r\n\nx"
    var it = str.lines(&s[0..3])
    assert(is(it.next(), ""))
    assert(is(it.next(), ""))
    assert(it.next().is_none())
}

#[test]
fn push_hex_widths() {
    var b: [u8; >..] = []
    str.push_hex(&mut b, 0xA, 1)
    b.push(32)
    str.push_hex(&mut b, 0xA, 4)
    b.push(32)
    str.push_hex(&mut b, 0x12345678, 12)   // at most eight digits
    assert(same(&b, "A 000A 12345678"))
}

#[test]
fn numbers_round_trip() {
    let vals: [u32; 5] = [0, 9, 10, 65535, 4000000000]
    for v in vals {
        var b: [u8; >..] = []
        str.push_u32(&mut b, v)
        assert(str.parse_u32(&b).unwrap_or(1) == v)
    }
}

#[test]
fn signed_numbers_round_trip() {
    let vals: [i32; 4] = [-2147483648, -1, 0, 2147483647]
    for v in vals {
        var b: [u8; >..] = []
        str.push_i32(&mut b, v)
        assert(str.parse_i32(&b).unwrap_or(7) == v)
    }
}
