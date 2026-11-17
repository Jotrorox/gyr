// mote: sim --target esp32c6 --until 35ms
// The ESP32-C6's HP core alone in deep sleep, woken by the LP timer's
// target 0 (docs/power.md §2, docs/sim_esp.md §14.3): N is in lp_sram,
// which deep sleep keeps, so it counts the wakes; the LP core is never
// started. Each boot: the cause (LP_RTC_TIMER after a wake), the count on
// the console, the timer 10 ms ahead (1360 counts of RC_SLOW), the sleep.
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
    power.wake_after(10.ms())
    power.sleep(Mode.DeepSleep, wake_on = [LP_RTC_TIMER])
}
