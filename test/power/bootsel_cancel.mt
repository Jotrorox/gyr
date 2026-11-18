// mote: sim --target rp2350 --until 300ms
// hal.power.bootsel_after and bootsel_cancel (docs/exec.md §13.2): armed
// 100 ms ahead, then the watchdog's count read back (CTRL.TIME: the
// microseconds left, 100 000 when armed, the RP2350 counting once a tick,
// docs/sim_rp2.md §7.1) 10 ms later, between 89 000 and 90 000; then
// disarmed, so nothing reboots and the run ends by until, asleep. A
// reading out of range fails the assert: a trap, whose reset the report
// would show.
use hal.{power, timer}

static var LEFT: u32 = 0

async fn main() {
    let ok = power.bootsel_after(100)
    await timer.after(10.ms())
    LEFT = WATCHDOG_CTRL.time as u32
    power.bootsel_cancel()
    assert(ok && LEFT > 89_000 && LEFT < 90_000)
    loop { await timer.after(1.s()) }
}
