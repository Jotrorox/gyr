// mote: size --sim --target attiny85
// Arithmetic on 64-bit operands, checked against values worked out
// outside the compiler (docs/avr.md §6.1, §6.6). The operands are static
// vars, so nothing folds: every operation runs on the part. arith64a.sim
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
    check(A +% B == 10000000001234567891)
    check(A -% B == 9999999998765432109)
    check(B -% A == 8446744074944119507)
    check(A *% B == 13863165702002180096)
    check(A & B == 159383552)
    check(A | B == 10000000001075184339)
    check(A ^ B == 10000000000915800787)
    check(~A == 8446744073709551615)
    check(A / B == 8100000067)
    check(A % B == 183951303)
    check(B / 3 == 411522630)
    check(A % 10 == 0)
    check(A / 4 == 2500000000000000000)
    check(A % 8 == 0)
    check(A *% 8 == 6213023705161793536)
    check(B * 2 == 2469135782)
    check(B + 1 == 1234567892)
    check(A - 1 == 9999999999999999999)
    check(A +% 255 == 10000000000000000255)
    check(A << 1 == 1553255926290448384)
    check(A >> 1 == 5000000000000000000)
    check(A << 3 == 6213023705161793536)
    check(A >> 3 == 1250000000000000000)
    check(A << 32 == 9937192577792999424)
    check(A >> 32 == 2328306436)
    check(A << 63 == 0)
    check(A >> 63 == 1)
    check(A << N == 6213023705161793536)
    check(A >> N == 1250000000000000000)
    check((A > B))
    check(!(A < B))
    check((A >= A))
    check(!(A <= B))
    check(!(A == B))
    check((A != B))
    check((B > 3))
    check(!(B < 3))
    check(!(A >= 18446744073709551615))
    check((A <= 18446744073709551615))
}
