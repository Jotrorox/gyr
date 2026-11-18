// mote: check
// fpu's bisection (docs/hw.md §15.2): the least of it. An image with f32
// turns the FPU on at its start (docs/thumb.md §3), then one product, then
// the boot ROM's reboot. Before the startup or'ed CP10 and CP11 into
// CPACR it stored them, which cleared the boot ROM's CP7, and the ROM's
// reboot took the NOCP UsageFault: no reboot, the LED dark.
//
//   1. 1.5 * 2 is 3 (an input from a static: not folded);
//   2. the reboot into BOOTSEL 2 s after the start.
use selftest

static var A: f32 = 1.5

async fn main() {
    let c = selftest.start()
    await selftest.check(A * 2.0 == 3.0, 1)
    await selftest.pass(&c, 2.s())
}
