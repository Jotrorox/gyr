// mote: check
// fpu's bisection (docs/hw.md §15.2): its preemption without f32 in the
// preempting task. A task at the high priority level computes in integers
// every 100 µs while main computes in f32: the exception entry and return
// with the FPU on (CONTROL.FPCA set in main, lazy stacking's reservation)
// but no FP state of the task's own.
//
//   1. main's sum of 1 / k with each step times 1.0001, k = 1..100, is
//      5.2294407 every time, while the task preempts it;
//   2. it ran more than 200 times by the task's 200th run;
//   3. the task's own t = t * 3 + k for k = 1..40 from 1, modulo 2^32, is
//      0xc7f7d625 every time;
//   4. the reboot into BOOTSEL 3 s after the start.
use selftest
use hal.timer

static var ZERO: f32 = 0.0
static RUNS: Atomic<u32> = Atomic.new(0)
static BAD: Atomic<u32> = Atomic.new(0)

#[executor(priority = high)]
async fn other() {
    while RUNS.load() < 1_000_000 {
        var t: u32 = 1
        var k: u32 = 1
        while k <= 40 {
            t = t *% 3 +% k
            k += 1
        }
        if t != 0xc7f7d625 {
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
    spawn other()
    var n: u32 = 0
    while RUNS.load() < 200 {
        await selftest.check(harmonic() == 5.2294407, 1)
        n += 1
    }
    await selftest.check(n > 200, 2)
    await selftest.check(BAD.load() == 0, 3)
    RUNS.store(1_000_000)
    await selftest.pass(&c, 3.s())
}
