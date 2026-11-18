// mote: sim --target esp32c3 --until 1500ms
// The reset causes the C3's RTC_CNTL gives (docs/sim_esp.md §15.1): 1 at
// power-on, 5 after a deep sleep's wake, 3 after the software reset of
// hal.cpu.restart, which is no wake (power.wake_cause() is None) and
// initialises the kept statics again (docs/power.md §3): K reads 7 at the
// power-on, 8 after the wake, and 7 again after the restart. Each boot
// waits for the host first: the USB-Serial-JTAG port is off the bus while
// the part sleeps and back 110 ms after the wake, its port open 300 ms
// later (docs/sim_esp.md §8.1).
use fmt
use hal.{cpu, power, usbjtag}

static var K: u32 in rtc_sram = 7

fn main() -> never {
    let _ = usbjtag.wait_host(1.s(), 400.ms())
    var log = fmt.logger(usbjtag.tx())
    let cause = RTC_CNTL_RESET_STATE.reset_cause_procpu as u32
    if power.wake_cause() == Some(RTC_CORE) {
        K += 1
        log.info("woken (cause {}), K {}: restart", cause, K)
        cpu.restart()
    }
    log.info("boot (cause {}), K {}", cause, K)
    if cause == 3 {
        loop {}
    }
    power.wake_after(1.ms())
    power.sleep(Mode.DeepSleep, wake_on = [RTC_CORE])
}
