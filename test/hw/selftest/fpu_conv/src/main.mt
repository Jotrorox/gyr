// mote: check
// fpu's bisection (docs/hw.md §15.2): its check 3 alone, the conversions
// to i32 (vcvt, saturating, NaN to 0, toward zero).
//
//   1. 1e10 to i32 saturates at 2147483647, -1e10 at -2147483648;
//   2. NaN is 0, 49.9 is 49, -49.9 is -49;
//   3. the reboot into BOOTSEL 2 s after the start.
use selftest

static var ZERO: f32 = 0.0
static var E10: f32 = 10000000000.0
static var NEAR: f32 = 49.9

async fn main() {
    let c = selftest.start()
    await selftest.check(E10 as i32 == 2147483647 && -E10 as i32 == -2147483648, 1)
    let nan = ZERO / ZERO
    await selftest.check(nan as i32 == 0 && NEAR as i32 == 49 && -NEAR as i32 == -49, 2)
    await selftest.pass(&c, 2.s())
}
