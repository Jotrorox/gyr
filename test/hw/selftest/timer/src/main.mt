// mote: check
// The timer self-test (docs/hw.md §15): the clocks clock_init sets up, the
// TIMER's 1 µs count, its alarm and the full executor's sleep in WFI.
//
//   1. a counted delay of 200 ms (cycles of clk_sys, the PLL's) reads
//      200 000 µs on the TIMER (ticks of clk_ref, the crystal's), within
//      0.1 %: the PLL runs at the clock the manifest says;
//   2. ten waits of 100 ms on the TIMER's alarm, each of 100 000 µs and
//      at most 100 µs more (ticks_of: one tick more than asked, then the
//      wake-up from WFI);
//   3. the reboot into BOOTSEL 6 s after the start: the host times it
//      against its own clock (test/hw/selftest.sh), so the crystal and
//      the TIMER are right to its tolerance.
use selftest
use hal.timer

async fn main() {
    let c = selftest.start()
    let t0 = selftest.us(&c)
    200.ms().spin()
    let spun = selftest.us(&c) - t0
    await selftest.check(spun >= 199_800 && spun <= 200_200, 1)
    var k: u32 = 0
    while k < 10 {
        let a = selftest.us(&c)
        await timer.after(100.ms())
        let waited = selftest.us(&c) - a
        await selftest.check(waited >= 100_000 && waited <= 100_100, 2)
        k += 1
    }
    await selftest.pass(&c, 6.s())
}
