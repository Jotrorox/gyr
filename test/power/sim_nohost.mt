// mote: sim --target esp32c3 --until 3500ms
// task 59's first wake counter, which logged right at boot: the
// USB-Serial-JTAG port is off the bus while the part sleeps, and after
// each wake the host's first SOF comes 110 ms later and its port opens
// 300 ms after that (the manifest's attach and open, docs/sim_esp.md
// §8.1). So only the cold boot's record reaches the log; each wake's
// first byte waits in the FIFO (the rest are dropped: no room) and is
// lost with the next sleep. hal.usbjtag.wait_host is the cure
// (test/hw/esp32c3/wake).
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
