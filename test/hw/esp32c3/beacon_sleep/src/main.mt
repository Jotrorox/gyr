// mote: size --std ../../../../../std
// The beacon's deep-sleep variant on the ESP32-C3 (Phase 3 task 61,
// docs/beacon.md §7): at each boot the SHT40 is read once, the Sample
// advertised for 3 s as mote-temp and written COBS-framed on the
// USB-Serial-JTAG port; then the RTC timer is armed for 30 s and the part
// sleeps deep, which resets it (docs/power.md). SEQ lives in rtc_sram,
// which the sleep keeps, so the sequence number counts on across the
// resets; the startup sets it to 0 at a cold boot alone.
use ble
use hal.{i2c, power, usbjtag}
use hal.arch.riscv.esp_ble
use hal.arch.riscv.esp_osi as osi
use sht40
use wake.once

static var SEQ: u16 in rtc_sram = 0

async fn main() -> never {
    let _ = spawn osi.run()                           // the blob's threads
    var bus = i2c.i2c(GPIO6, GPIO7)
    var sensor = sht40.new(&mut bus)
    var log = usbjtag.tx()
    var adv = (await ble.init(esp_ble.start().expect("ble init"), b"mote-temp")).expect("ble init")
    await once(&mut sensor, &mut adv, &mut log, SEQ)
    SEQ +%= 1
    bus.leak()
    log.leak()
    power.wake_after(30.s())
    power.sleep(Mode.DeepSleep, wake_on = [RTC_CORE])
}
