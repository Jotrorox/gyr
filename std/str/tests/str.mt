// std.str under `mote test` (docs/stacks.md §8): the builders append to
// a growing array on the caller's data stack; the queries read slices.
use str

#[test]
fn builds_numbers() {
    var b: [u8; >..] = []
    str.push_u32(&mut b, 0)
    b.push(32)
    str.push_u32(&mut b, 4294967295)
    b.push(32)
    str.push_i32(&mut b, -305)
    assert(str.eq(&b, "0 4294967295 -305"))
}

#[test]
fn builds_hex_and_padding() {
    var b: [u8; >..] = "0x"
    str.push_hex(&mut b, 0xBEEF, 4)
    str.push_repeat(&mut b, 46, 3)
    str.push_bytes(&mut b, "ok")
    assert(str.eq(&b, "0xBEEF...ok"))
    assert(b.len() == 11)
}

#[test]
fn queries() {
    let s = "  temp=21 \n"
    let t = str.trim(s)
    assert(str.starts_with(t, "temp"))
    assert(str.ends_with(t, "21"))
    assert(!str.ends_with(t, "x21"))
    assert(str.find(t, 61).unwrap_or(99) == 4)
    assert(str.find(t, 33).is_none())
    assert(str.count(s, 32) == 3)
    assert(str.parse_u32(&t[5..7]).unwrap_or(0) == 21)
    assert(str.parse_u32("4294967296").is_none())
    assert(str.parse_u32("12a").is_none())
    assert(str.parse_u32("").is_none())
}

#[test]
fn builds_on_a_scratch_loop() {
    var total: usize = 0
    for i in 0..5 {
        var line: [u8; >..] = "n="
        str.push_u32(&mut line, i * 100)
        total += line.len()
    }
    assert(total == 2 + 1 + 4 * 2 + 4 * 3)
}

// push_bytes is one extend (docs/stacks.md §8.1): every length from 0 to
// 40, each landing after the bytes before it; push_u64's digits too.
#[test]
fn appends_every_length() {
    var src: [u8; 40] = [0; 40]
    for i in 0..40 { src[i] = (65 + i) as u8 }
    var b: [u8; >..] = []
    var at: usize = 0
    for n in 0..41 {
        str.push_bytes(&mut b, &src[40 - n..40])
        for i in 0..n { assert(b[at + i] == src[40 - n + i]) }
        at += n
        assert(b.len() == at)
    }
    var d: [u8; >..] = []
    str.push_u64(&mut d, 18446744073709551615)
    d.push(32)
    str.push_u64(&mut d, 7)
    assert(str.eq(&d, "18446744073709551615 7"))
}
