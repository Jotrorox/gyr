// mote: check
// fpu's bisection (docs/hw.md §15.2): its checks 1 and 2 alone, each f32
// result compared with == to the literal whose nearest f32 it must be.
//
//   1. 3 / 7 is 0.42857143, 0.1 + 0.2 is 0.3, x * x - y / 4 + 0.5 at
//      x = 7, y = 2 is 49;
//   2. 2^24 + 1 rounds to 2^24; 1 / 0 is above every finite f32, and
//      0 / 0 is NaN (unequal to itself);
//   3. the reboot into BOOTSEL 2 s after the start.
use selftest

static var X: f32 = 7.0
static var Y: f32 = 2.0
static var THREE: f32 = 3.0
static var SEVEN: f32 = 7.0
static var TENTH: f32 = 0.1
static var FIFTH: f32 = 0.2
static var BIG: f32 = 16777216.0
static var ZERO: f32 = 0.0

async fn main() {
    let c = selftest.start()
    await selftest.check(THREE / SEVEN == 0.42857143, 1)
    await selftest.check(TENTH + FIFTH == 0.3, 1)
    await selftest.check(X * X - Y / 4.0 + 0.5 == 49.0, 1)
    await selftest.check(BIG + 1.0 == 16777216.0, 2)
    let one: f32 = 1.0
    let inf = one / ZERO
    let nan = ZERO / ZERO
    await selftest.check(inf > 340000000000000000000000000000000000000.0, 2)
    await selftest.check(nan != nan, 2)
    await selftest.pass(&c, 2.s())
}
