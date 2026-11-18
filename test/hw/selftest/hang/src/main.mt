// mote: check
// The self-test that hangs (docs/hw.md §15.2): the watchdog's way back,
// on purpose. Checks 1 and 2 hold, then main sleeps for ever in WFE with
// no reboot to come but the one check 2 armed: back 8 + 2 s after the
// start, which test/hw/selftest.sh -f reads as "stopped after check 2".
use selftest
use hal.cpu

async fn main() {
    let c = selftest.start()
    await selftest.check(selftest.us(&c) < 1_000_000, 1)
    await selftest.check(2 + 2 == 4, 2)
    loop { cpu.wfe() }
}
