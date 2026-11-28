// mote: check --host linux-x86_64
// An unsigned division or remainder by a constant is a multiply by its
// reciprocal on x86-64 (docs/x64.md §5): each against the same division by
// a divisor read from a static (div), over values that cross the
// reciprocal's rounding, for u32 and u64; main returns 0 when all agree.
// 7, 1000 and 641 take the reciprocal with the add; 3, 10, 26 and 1600016
// the shorter form, a multiply and a shift (libdivide's test, §5).
// host_corpus runs it on every host.
static var d7: u64 = 7
static var d1000: u64 = 1000
static var d641: u64 = 641
static var dbig: u64 = 0xFFFF_FFFF_FFFF_FFFB
static var d3: u64 = 3
static var d10: u64 = 10
static var d26: u64 = 26
static var dv: u64 = 1600016
static var e3: u32 = 3
static var e10: u32 = 10
static var e26: u32 = 26
static var ev: u32 = 1600016
static var e7: u32 = 7
static var e1000: u32 = 1000
static var ebig: u32 = 0xFFFF_FFFB

fn check64(n: u64) -> bool {
    n / 7 == n / d7 && n % 7 == n % d7 && n / 1000 == n / d1000 && n % 1000 == n % d1000 &&
        n / 641 == n / d641 && n % 641 == n % d641 &&
        n / 0xFFFF_FFFF_FFFF_FFFB == n / dbig && n % 0xFFFF_FFFF_FFFF_FFFB == n % dbig && n / 3 == n / d3 &&
        n % 3 == n % d3 && n / 10 == n / d10 && n % 10 == n % d10 && n / 26 == n / d26 && n % 26 == n % d26 &&
        n / 1600016 == n / dv && n % 1600016 == n % dv
}

fn check32(n: u32) -> bool {
    n / 7 == n / e7 && n % 7 == n % e7 && n / 1000 == n / e1000 && n % 1000 == n % e1000 &&
        n / 0xFFFF_FFFB == n / ebig && n % 0xFFFF_FFFB == n % ebig && n / 3 == n / e3 && n % 3 == n % e3 &&
        n / 10 == n / e10 && n % 10 == n % e10 && n / 26 == n / e26 && n % 26 == n % e26 &&
        n / 1600016 == n / ev && n % 1600016 == n % ev
}

fn main() -> u8 {
    var x: u64 = 88172645463325252
    var i: u32 = 0
    while i < 20000 {
        x ^= x << 13
        x ^= x >> 7
        x ^= x << 17
        if !check64(x) { return 1 }
        if !check64(i as u64) { return 2 }
        if !check64(0xFFFF_FFFF_FFFF_FFFF - i as u64) { return 3 }
        if !check32(x as u32) { return 4 }
        if !check32(0xFFFF_FFFF - i) { return 5 }
        if !check32(i) { return 6 }
        i += 1
    }
    0
}
