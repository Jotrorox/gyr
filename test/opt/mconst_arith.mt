// mote: ir --after mconst
// Folding computes what the backend would (docs/passes.md §4): in the
// result's width, signed or unsigned by type. Each function is called
// once, with constants, so its parameters are those constants:
//   s8(-7, 2):   -7 / 2 = -3, -7 % 2 = -1, -7 >> 1 = -4, -(-7) = 7: sum -1
//   u8ops(200, 7): 28 ^ 4 | 50 & 248 = 24 | 48 = 56
//   wide(2^40, 2^30): the product wraps to 0 in 64 bits; + 2^43
//   cmp(-1, 65000): true
//   conv(-2): 65534
//   sub_opt(5) is None (5 -? 10 overflows u8), mul_opt(-7) is None
//   (-140 does not fit i8), mul_opt2(6) is Some(120).
fn s8(a: i8, b: i8) -> i8 { (a / b) +% (a % b) +% (a >> 1) +% -a }
fn u8ops(a: u8, b: u8) -> u8 { (a / b) ^ (a % b) | (a >> 2) & ~b }
fn wide(a: u64, b: u64) -> u64 { a *% b +% (a << 3) }
fn cmp(a: i16, b: u16) -> bool { a < 0 && b > 60000 }
fn conv(a: i8) -> u16 { a as u16 }
fn sub_opt(a: u8) -> Option<u8> { a -? 10 }
fn mul_opt(a: i8) -> Option<i8> { a *? 20 }
fn mul_opt2(a: i8) -> Option<i8> { a *? 20 }

fn main() -> never {
    let a = s8(-7, 2)
    let b = u8ops(200, 7)
    let c = wide(1099511627776, 1073741824)
    let d = cmp(-1, 65000)
    let e = conv(-2)
    let f = sub_opt(5)
    let g = mul_opt(-7)
    let h = mul_opt2(6)
    loop {}
}
