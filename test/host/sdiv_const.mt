// mote: check --host linux-x86_64
// A signed division or remainder by a constant is a multiply by its magic
// number, or by a power of two a biased shift, on x86-64 (docs/x64.md §5):
// each against the same division by a divisor read from a static (idiv),
// over values of both signs, at the extremes, and across the magic's
// rounding, for i64, i32 and i16; main returns 0 when all agree. host_corpus
// runs it on every host.
static var d3: i64 = 3
static var d7: i64 = 7
static var d10: i64 = 10
static var d16: i64 = 16
static var d641: i64 = 641
static var dbig: i64 = 2147483647
static var e3: i32 = 3
static var e7: i32 = 7
static var e10: i32 = 10
static var e2: i32 = 2
static var e1000: i32 = 1000
static var f10: i16 = 10
static var f8: i16 = 8

fn check64(n: i64) -> bool {
    n / 3 == n / d3 && n % 3 == n % d3 && n / 7 == n / d7 && n % 7 == n % d7 && n / 10 == n / d10 &&
        n % 10 == n % d10 && n / 16 == n / d16 && n % 16 == n % d16 && n / 641 == n / d641 &&
        n % 641 == n % d641 && n / 2147483647 == n / dbig && n % 2147483647 == n % dbig
}

fn check32(n: i32) -> bool {
    n / 3 == n / e3 && n % 3 == n % e3 && n / 7 == n / e7 && n % 7 == n % e7 && n / 10 == n / e10 &&
        n % 10 == n % e10 && n / 2 == n / e2 && n % 2 == n % e2 && n / 1000 == n / e1000 &&
        n % 1000 == n % e1000
}

fn check16(n: i16) -> bool {
    n / 10 == n / f10 && n % 10 == n % f10 && n / 8 == n / f8 && n % 8 == n % f8
}

fn main() -> u8 {
    var x: u64 = 88172645463325252
    var i: u32 = 0
    while i < 20000 {
        x ^= x << 13
        x ^= x >> 7
        x ^= x << 17
        let k = i as i64
        if !check64(x as i64) { return 1 }
        if !check64(k) || !check64(-k) { return 2 }
        if !check64(9223372036854775807 - k) || !check64(-9223372036854775807 - 1 + k) { return 3 }
        if !check32(x as i32) || !check32(k as i32) || !check32(-(k as i32)) { return 4 }
        if !check32(2147483647 - k as i32) || !check32(-2147483647 - 1 + k as i32) { return 5 }
        if !check16(x as i16) || !check16((k % 32768) as i16) || !check16(-((k % 32768) as i16)) {
            return 6
        }
        i += 1
    }
    0
}
