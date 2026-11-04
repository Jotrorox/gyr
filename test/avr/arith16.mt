// mote: size --sim --target attiny85
// Arithmetic on 16-bit operands, checked against values worked out
// outside the compiler (docs/avr.md §6.1, §6.6). The operands are static
// vars, so nothing folds: every operation runs on the part. arith16.sim
// expects `fails` to stay 0 and `checks` to count every check.
static var A: u16 = 50000
static var B: u16 = 1234
static var C: i16 = -30000
static var D: i16 = 123
static var N: u8 = 3

static var checks: u8 = 0
static var fails: u8 = 0

fn check(ok: bool) {
    checks = checks +% 1
    if !ok { fails = fails +% 1 }
}

fn main() {
    check(A +% B == 51234)
    check(A -% B == 48766)
    check(B -% A == 16770)
    check(A *% B == 30624)
    check(A & B == 80)
    check(A | B == 51154)
    check(A ^ B == 51074)
    check(~A == 15535)
    check(A / B == 40)
    check(A % B == 640)
    check(B / 3 == 411)
    check(A % 10 == 0)
    check(A / 4 == 12500)
    check(A % 8 == 0)
    check(A *% 8 == 6784)
    check(B * 2 == 2468)
    check(B + 1 == 1235)
    check(A - 1 == 49999)
    check(A +% 255 == 50255)
    check(A << 1 == 34464)
    check(A >> 1 == 25000)
    check(A << 3 == 6784)
    check(A >> 3 == 6250)
    check(A << 8 == 20480)
    check(A >> 8 == 195)
    check(A << 15 == 0)
    check(A >> 15 == 1)
    check(A << N == 6784)
    check(A >> N == 6250)
    check((A > B))
    check(!(A < B))
    check((A >= A))
    check(!(A <= B))
    check(!(A == B))
    check((A != B))
    check((B > 3))
    check(!(B < 3))
    check(!(A >= 65535))
    check((A <= 65535))
    check(!((A +? B).is_none()))
    check(((B -? A).is_none()))
    check(((A *? B).is_none()))
    check(!((B *? 2).is_none()))
    check(C +% D == (-29877))
    check(C -% D == (-30123))
    check(D -% C == 30123)
    check(C *% D == (-19984))
    check(-C == 30000)
    check(-D == (-123))
    check(C / D == (-243))
    check(C % D == (-111))
    check(D / C == 0)
    check(C / -3 == 10000)
    check(C % 5 == 0)
    check(C / 4 == (-7500))
    check(C + D == (-29877))
    check(D - C == 30123)
    check(D * 3 == 369)
    check(C >> 1 == (-15000))
    check(C << 1 == 5536)
    check(C >> 3 == (-3750))
    check(C << 3 == 22144)
    check(C >> 15 == (-1))
    check(C << 15 == 0)
    check(C >> N == (-3750))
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
    check(C as u16 == 35536)
    check(A as i16 == (-15536))
}
