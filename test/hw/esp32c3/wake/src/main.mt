// mote: size
// Counts its own deep-sleep wakes (Phase 3 task 59, docs/power.md §7): WAKES
// lives in rtc_sram, which deep sleep keeps, so it counts on across the
// resets that end each sleep; the startup sets it to 0 at a cold boot
// alone (WAKE_RESET). The USB-Serial-JTAG port leaves the bus while the
// part sleeps, so each boot first waits for the host to enumerate it again
// (its first SOF, at most 2 s, then 1 s for its port to open), logs on it,
// waits for the host to take the record, and sleeps until the RTC timer's
// next period: a wake every 3 s, however long the host took. The sleep is
// typed never.
use fmt
use hal.{power, usbjtag}

static var WAKES: u32 in rtc_sram = 0

fn main() -> never {
    let _ = usbjtag.wait_host(2.s(), 1.s())
    var log = fmt.logger(usbjtag.tx())
    if power.wake_cause() == Some(RTC_CORE) {
        WAKES += 1
        log.info("wake {}", WAKES)
    } else {
        log.info("cold boot")
    }
    var tx = fmt.close(log)
    let _ = usbjtag.wait_sent(&mut tx, 100.ms())
    tx.leak()
    power.wake_every(3.s())
    power.sleep(Mode.DeepSleep, wake_on = [RTC_CORE])
}
