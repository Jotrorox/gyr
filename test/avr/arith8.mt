// mote: size --sim --target attiny85
// Arithmetic on 8-bit operands, checked against values worked out
// outside the compiler (docs/avr.md §6.1, §6.6). The operands are static
// vars, so nothing folds: every operation runs on the part. arith8.sim
// expects `fails` to stay 0 and `checks` to count every check.
static var A: u8 = 200
static var B: u8 = 77
static var C: i8 = -100
static var D: i8 = 7
static var N: u8 = 3

static var checks: u8 = 0
static var fails: u8 = 0

fn check(ok: bool) {
    checks = checks +% 1
    if !ok { fails = fails +% 1 }
}

fn main() {
    check(A +% B == 21)
    check(A -% B == 123)
    check(B -% A == 133)
    check(A *% B == 40)
    check(A & B == 72)
    check(A | B == 205)
    check(A ^ B == 133)
    check(~A == 55)
    check(A / B == 2)
    check(A % B == 46)
    check(B / 3 == 25)
    check(A % 10 == 0)
    check(A / 4 == 50)
    check(A % 8 == 0)
    check(A *% 8 == 64)
    check(B * 2 == 154)
    check(B + 1 == 78)
    check(A - 1 == 199)
    check(A +% 255 == 199)
    check(A << 1 == 144)
    check(A >> 1 == 100)
    check(A << 3 == 64)
    check(A >> 3 == 25)
    check(A << 4 == 128)
    check(A >> 4 == 12)
    check(A << 7 == 0)
    check(A >> 7 == 1)
    check(A << N == 64)
    check(A >> N == 25)
    check((A > B))
    check(!(A < B))
    check((A >= A))
    check(!(A <= B))
    check(!(A == B))
    check((A != B))
    check((B > 3))
    check(!(B < 3))
    check(!(A >= 255))
    check((A <= 255))
    check(((A +? B).is_none()))
    check(((B -? A).is_none()))
    check(((A *? B).is_none()))
    check(!((B *? 2).is_none()))
    check(C +% D == (-93))
    check(C -% D == (-107))
    check(D -% C == 107)
    check(C *% D == 68)
    check(-C == 100)
    check(-D == (-7))
    check(C / D == (-14))
    check(C % D == (-2))
    check(D / C == 0)
    check(C / -3 == 33)
    check(C % 5 == 0)
    check(C / 4 == (-25))
    check(C + D == (-93))
    check(D - C == 107)
    check(D * 3 == 21)
    check(C >> 1 == (-50))
    check(C << 1 == 56)
    check(C >> 3 == (-13))
    check(C << 3 == (-32))
    check(C >> 7 == (-1))
    check(C << 7 == 0)
    check(C >> N == (-13))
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
    check(C as u8 == 156)
    check(A as i8 == (-56))
}
