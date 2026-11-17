// mote-temp advertising on an ESP32-C3 (docs/blob_osi.md §7): the
// controller brought up behind the blob OS layer, then drivers.ble's
// Advertiser with a counter as its payload, a new value every second.
// The board run is test/hw/esp32c3/ble.sh: a phone's BLE scanner lists
// mote-temp.
use ble
use exec.full.timeout_wait
use hal.arch.riscv.esp_ble
use hal.arch.riscv.esp_osi as osi

async fn main() {
    let _ = spawn osi.run()
    let hci = match esp_ble.start() {
        Ok(h) => h,
        Err(_) => return,
    }
    var adv = match await ble.advertiser(hci) {
        Ok(a) => a,
        Err(_) => return,
    }
    var count: u16 = 0
    var frame: [u8; 2] = [0; 2]
    let _ = await adv.advertise(b"mote-temp", &frame, 1.s())
    loop {
        await timeout_wait(1.s())
        count +%= 1
        frame[0] = (count >> 8) as u8
        frame[1] = count as u8
        let _ = await adv.update(&frame)
    }
}
