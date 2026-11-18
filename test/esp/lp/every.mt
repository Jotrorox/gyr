// mote: sim --target esp32c6 --until 35ms
// power.wake_every on the ESP32-C6 (docs/power.md §2): each boot spins a
// different time (1 ms more each wake) before it sleeps, and the LP
// timer's target 0 still wakes the HP core every 10 ms from the alarm
// before (1360 counts of RC_SLOW from the last target), not 10 ms from
// the sleep: the wakes at 10, 20 and 30 ms whatever the boot took.
use fmt
use hal.{power, usbjtag}

static var N: u32 in lp_sram = 0

fn main() -> never {
    var log = fmt.logger(usbjtag.tx())
    if power.wake_cause() == Some(LP_RTC_TIMER) {
        N += 1
        log.info("woken by the LP timer, {}", N)
    } else {
        log.info("cold boot")
    }
    var k: u32 = 0
    while k < N {
        1.ms().spin()
        k += 1
    }
    power.wake_every(10.ms())
    power.sleep(Mode.DeepSleep, wake_on = [LP_RTC_TIMER])
}
