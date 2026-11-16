// mote: check
// The self-test that fails (docs/hw.md §15): the failure path, on
// purpose. Checks 1 and 2 hold, check 3 cannot (the TIMER does not read
// 1000 s a few milliseconds after the start), so the part never reboots
// into BOOTSEL and the LED on GPIO25 blinks three times, then stays dark
// for 1.5 s, over and over, until someone holds BOOTSEL and plugs the
// board in again. test/hw/selftest.sh runs it only with -f, last.
use selftest

async fn main() {
    let c = selftest.start()
    await selftest.check(selftest.us(&c) < 1_000_000, 1)
    await selftest.check(2 + 2 == 4, 2)
    await selftest.check(selftest.us(&c) > 1_000_000_000, 3)
    await selftest.pass(&c, 2.s())
}
