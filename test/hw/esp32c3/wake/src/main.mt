// mote: size
// Counts its own deep-sleep wakes (Phase 3 task 59, docs/power.md): WAKES
// lives in rtc_sram, which deep sleep keeps, so it counts on across the
// resets that end each sleep; the startup sets it to 0 at a cold boot
// alone (WAKE_RESET). Each boot logs on the USB-Serial-JTAG console, arms
// the RTC timer for one second and sleeps; the sleep is typed never.
use fmt
use hal.{power, usbjtag}

static var WAKES: u32 in rtc_sram = 0

fn main() -> never {
    var log = fmt.logger(usbjtag.tx())
    if power.wake_cause() == Some(RTC_CORE) {
        WAKES += 1
        log.info("wake {}", WAKES)
    } else {
        log.info("cold boot")
    }
    power.wake_after(1.s())
    power.sleep(Mode.DeepSleep, wake_on = [RTC_CORE])
}
