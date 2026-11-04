// mote: size --sim --target attiny85
// Arithmetic on 64-bit operands, checked against values worked out
// outside the compiler (docs/avr.md §6.1, §6.6). The operands are static
// vars, so nothing folds: every operation runs on the part. arith64b.sim
// expects `fails` to stay 0 and `checks` to count every check.
static var A: u64 = 10000000000000000000
static var B: u64 = 1234567891
static var C: i64 = -9000000000000000000
static var D: i64 = 987654321
static var N: u8 = 3

static var checks: u8 = 0
static var fails: u8 = 0

fn check(ok: bool) {
    checks = checks +% 1
    if !ok { fails = fails +% 1 }
}

fn main() {
    check(!((A +? B).is_none()))
    check(((B -? A).is_none()))
    check(((A *? B).is_none()))
    check(!((B *? 2).is_none()))
    check(C +% D == (-8999999999012345679))
    check(C -% D == (-9000000000987654321))
    check(D -% C == 9000000000987654321)
    check(C *% D == (-4091544907016306688))
    check(-C == 9000000000000000000)
    check(-D == (-987654321))
    check(C / D == (-9112499999))
    check(C % D == (-875154321))
    check(D / C == 0)
    check(C / -3 == 3000000000000000000)
    check(C % 5 == 0)
    check(C / 4 == (-2250000000000000000))
    check(C + D == (-8999999999012345679))
    check(D - C == 9000000000987654321)
    check(D * 3 == 2962962963)
    check(C >> 1 == (-4500000000000000000))
    check(C << 1 == 446744073709551616)
    check(C >> 3 == (-1125000000000000000))
    check(C << 3 == 1786976294838206464)
    check(C >> 63 == (-1))
    check(C << 63 == 0)
    check(C >> N == (-1125000000000000000))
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
    check(C as u64 == 9446744073709551616)
    check(A as i64 == (-8446744073709551616))
}
