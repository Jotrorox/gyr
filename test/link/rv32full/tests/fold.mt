// mote: test
// C that calls back into Mote (docs/cabi.md §6, §10): fold() calls the
// #[c_callback] fn it is handed, report() calls mote_report by its name;
// c-layout structs by value both ways (Pair in a0, Stats through the
// result address), 64-bit arguments in register pairs and on the stack,
// and ?&T as a pointer that may be null.
struct Pair c {
    lo: u16,
    hi: u16,
}

struct Stats c {
    sum: u32,
    count: u32,
    min: u8,
    max: u8,
}

extern "C" {
    fn fold(data: &[u8], step: fn(u32, u8) -> u32, acc: u32) -> u32
    fn report(value: u32) -> u32
    fn swap_pair(p: Pair) -> Pair
    fn measure(data: &[u8]) -> Stats
    fn wide(a: u8, b: u64, c: u16, d: u64, e: i8) -> u64
    fn bump(counter: ?&mut u32, s: ?&Stats)
}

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
fn pointer() {
    let s: [u8; 3] = [1, 2, 3]
    assert(fold(&s, mix, 5) == ((5 * 31 + 1) * 31 + 2) * 31 + 3)
}

#[test]
fn by_name() {
    assert(report(10) == 21)
    assert(reported == 7)
}

#[test]
fn structs() {
    let p = swap_pair(Pair { lo: 0x1234, hi: 0xABCD })
    assert(p.lo == 0xABCD && p.hi == 0x1234)
    let d: [u8; 4] = [9, 200, 3, 50]
    let st = measure(&d)
    assert(st.sum == 262 && st.count == 4 && st.min == 3 && st.max == 200)
    var n: u32 = 1
    bump(Some(&mut n), Some(&st))
    assert(n == 5)
    bump(None, Some(&st))
}

#[test]
fn wide_args() {
    assert(wide(1, 0x1_0000_0000, 2, 0x2_0000_0000, -1) == 0x3_0000_0002)
}
