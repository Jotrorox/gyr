// mote: test
// The module mote bindgen makes of fixture.h (docs/bindgen.md §7), called
// into the fixture archives libcrc.a and libfold.a: the constants of its
// macros, raw pointers from references, a callback through the typedef'd
// function pointer, c structs by value both ways and behind pointers.
use c.fixture

static var reported: u32 = 0

#[c_callback]
fn mix(acc: u32, b: u8) -> u32 {
    acc * 31 + b as u32
}

#[c_callback]
fn mote_report(code: u32, value: u32) -> u32 {
    reported = code
    value * 2
}

#[test]
fn crc() {
    let s: [u8; 9] = [0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39]
    assert(fixture.crc32(&s[0], 9) == fixture.CRC32_CHECK)
    assert(fixture.crc32_calls() == 1)
}

#[test]
fn callbacks() {
    let s: [u8; 3] = [1, 2, 3]
    let seed = fixture.FOLD_SEED as u32
    assert(fixture.fold(&s[0], 3, mix, seed) == ((seed * 31 + 1) * 31 + 2) * 31 + 3)
    assert(fixture.report(10) == 21)
    assert(reported == 7)
}

#[test]
fn structs() {
    let p = fixture.swap_pair(fixture.pair { lo: 0x1234, hi: 0xABCD })
    assert(p.lo == 0xABCD && p.hi == 0x1234)
    let d: [u8; 4] = [9, 200, 3, 50]
    let st = fixture.measure(&d[0], 4)
    assert(st.sum == 262 && st.count == 4 && st.min == 3 && st.max == 200)
    var n: u32 = 1
    fixture.bump(&mut n, &st)
    assert(n == 5)
    assert(fixture.wide(1, 0x1_0000_0000, 2, 0x2_0000_0000, -1) == 0x3_0000_0002)
}
