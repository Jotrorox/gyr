// mote: size --std ../../../../../std
// doc.pdf's BLE temperature beacon on the ESP32-C3 (Phase 3 task 61,
// docs/beacon.md): every 5 s the SHT40 on I2C0 is read, the reading
// becomes common.frame's Sample, advertised as mote-temp's manufacturer
// data by drivers.ble over Espressif's controller (the blob behind the
// blob OS layer), and the same 13 bytes go out COBS-framed with a CRC-8
// on the USB-Serial-JTAG port, which `mote flash --monitor --frames`
// decodes. mote size prints the C objects on their own lines and Mote's
// bytes beside them (docs/link.md §8.1).
use ble
use hal.{i2c, usbjtag}
use hal.arch.riscv.esp_ble
use hal.arch.riscv.esp_osi as osi
use sample.sample
use sht40

async fn main() {
    let _ = spawn osi.run()                           // the blob's threads
    var bus = i2c.i2c(GPIO6, GPIO7)
    var sensor = sht40.new(&mut bus)
    var log = usbjtag.tx()
    var adv = (await ble.init(esp_ble.start().expect("ble init"), b"mote-temp")).expect("ble init")
    let _ = await sample(&mut sensor, &mut adv, &mut log)
    bus.leak()
    log.leak()
}
