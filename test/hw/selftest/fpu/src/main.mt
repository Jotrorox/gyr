// mote: check
// The FPU self-test (docs/hw.md §15, docs/thumb.md §6.11): f32 on the
// Cortex-M33's single-precision FPU, each result compared with == to the
// literal whose nearest f32 it must be (one bit pattern; the inputs come
// from statics, so nothing is folded at compile time), and the FP
// registers kept across a preemption: a task at the high priority level
// computes in f32 every 100 µs while main does (lazy stacking, the
// extended frame).
//
//   1. 3 / 7 is 0.42857143 (0x3edb6db7), 0.1 + 0.2 is 0.3 (0x3e99999a),
//      x * x - y / 4 + 0.5 at x = 7, y = 2 is 49;
//   2. 2^24 + 1 rounds to 2^24; 1 / 0 is above every finite f32, and
//      0 / 0 is NaN (unequal to itself);
//   3. conversions: 1e10 to i32 saturates at 2147483647, -1e10 at
//      -2147483648, NaN is 0, 49.9 is 49, -49.9 is -49;
//   4. the sum of 1 / k with each step times 1.0001, k = 1..100, is
//      5.2294407 (0x40a75794), in main while the high task preempts it
//      200 times;
//   5. the high task's own sum, t = t * 1.5 - k for k = 1..40 from 1, is
//      -55286568 (0xcc52e6ca) every time;
//   6. the reboot into BOOTSEL 4 s after the start.
use selftest
use hal.timer

static var X: f32 = 7.0
static var Y: f32 = 2.0
static var THREE: f32 = 3.0
static var SEVEN: f32 = 7.0
static var TENTH: f32 = 0.1
static var FIFTH: f32 = 0.2
static var BIG: f32 = 16777216.0
static var ZERO: f32 = 0.0
static var E10: f32 = 10000000000.0
static var NEAR: f32 = 49.9
static RUNS: Atomic<u32> = Atomic.new(0)
static BAD: Atomic<u32> = Atomic.new(0)

#[executor(priority = high)]
async fn other() {
    while RUNS.load() < 1_000_000 {
        var t: f32 = 1.0
        var k: u32 = 1
        while k <= 40 {
            t = t * 1.5 - k as f32
            k += 1
        }
        if t != -55286568.0 {
            BAD.add(1)
        }
        RUNS.add(1)
        await timer.after(100.us())
    }
}

fn harmonic() -> f32 {
    let one: f32 = 1.0
    var s: f32 = ZERO
    var k: u32 = 1
    while k <= 100 {
        s = s * 1.0001 + one / k as f32
        k += 1
    }
    s
}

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
    await selftest.check(E10 as i32 == 2147483647 && -E10 as i32 == -2147483648, 3)
    await selftest.check(nan as i32 == 0 && NEAR as i32 == 49 && -NEAR as i32 == -49, 3)
    spawn other()
    var n: u32 = 0
    while RUNS.load() < 200 {
        await selftest.check(harmonic() == 5.2294407, 4)
        n += 1
    }
    await selftest.check(n > 200, 4)
    await selftest.check(BAD.load() == 0, 5)
    RUNS.store(1_000_000)
    await selftest.pass(&c, 4.s())
}
