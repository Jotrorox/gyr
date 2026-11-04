// mote: size --sim --target attiny85
// Arithmetic on 32-bit operands, checked against values worked out
// outside the compiler (docs/avr.md §6.1, §6.6). The operands are static
// vars, so nothing folds: every operation runs on the part. arith32.sim
// expects `fails` to stay 0 and `checks` to count every check.
static var A: u32 = 3000000000
static var B: u32 = 98765
static var C: i32 = -2000000000
static var D: i32 = 4567
static var N: u8 = 3

static var checks: u8 = 0
static var fails: u8 = 0

fn check(ok: bool) {
    checks = checks +% 1
    if !ok { fails = fails +% 1 }
}

fn main() {
    check(A +% B == 3000098765)
    check(A -% B == 2999901235)
    check(B -% A == 1295066061)
    check(A *% B == 2386118144)
    check(A & B == 0)
    check(A | B == 3000098765)
    check(A ^ B == 3000098765)
    check(~A == 1294967295)
    check(A / B == 30375)
    check(A % B == 13125)
    check(B / 3 == 32921)
    check(A % 10 == 0)
    check(A / 4 == 750000000)
    check(A % 8 == 0)
    check(A *% 8 == 2525163520)
    check(B * 2 == 197530)
    check(B + 1 == 98766)
    check(A - 1 == 2999999999)
    check(A +% 255 == 3000000255)
    check(A << 1 == 1705032704)
    check(A >> 1 == 1500000000)
    check(A << 3 == 2525163520)
    check(A >> 3 == 375000000)
    check(A << 16 == 1577058304)
    check(A >> 16 == 45776)
    check(A << 31 == 0)
    check(A >> 31 == 1)
    check(A << N == 2525163520)
    check(A >> N == 375000000)
    check((A > B))
    check(!(A < B))
    check((A >= A))
    check(!(A <= B))
    check(!(A == B))
    check((A != B))
    check((B > 3))
    check(!(B < 3))
    check(!(A >= 4294967295))
    check((A <= 4294967295))
    check(!((A +? B).is_none()))
    check(((B -? A).is_none()))
    check(((A *? B).is_none()))
    check(!((B *? 2).is_none()))
    check(C +% D == (-1999995433))
    check(C -% D == (-2000004567))
    check(D -% C == 2000004567)
    check(C *% D == 1395438592)
    check(-C == 2000000000)
    check(-D == (-4567))
    check(C / D == (-437924))
    check(C % D == (-1092))
    check(D / C == 0)
    check(C / -3 == 666666666)
    check(C % 5 == 0)
    check(C / 4 == (-500000000))
    check(C + D == (-1999995433))
    check(D - C == 2000004567)
    check(D * 3 == 13701)
    check(C >> 1 == (-1000000000))
    check(C << 1 == 294967296)
    check(C >> 3 == (-250000000))
    check(C << 3 == 1179869184)
    check(C >> 31 == (-1))
    check(C << 31 == 0)
    check(C >> N == (-250000000))
    check((C < D))
    check(!(C > D))
    check((C <= C))
    check((D >= C))
    check((C < 0))
    check((D > 0))
    check(!(C > -1))
    check(!(D <= -1))
    check(!((C -? D).is_none()))
    check(((C *? D).is_none()))
    check(!((D *? D).is_none()))
    check(C as u32 == 2294967296)
    check(A as i32 == (-1294967296))
}
