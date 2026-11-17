// mote: check --std ../../../std
// The BLE controller brought up on the simulated ESP32-C3 (docs/blob_osi.md
// §6.3, §9): drivers.ble's example as far as the stub PHY lets it go.
// osi.run() serves the blob's threads, esp_ble.start() initialises the
// controller from Espressif's archive and the mask ROM, and the stub PHY
// (libphy_stub.a, named in mote.toml in place of libphy.a and libbtbb.a)
// reports no radio: start() gives NoRadio, which the console log says.
use ble
use exec.full.timeout_wait
use fmt
use hal.arch.riscv.esp_ble
use hal.arch.riscv.esp_osi as osi
use hal.usbjtag

async fn main() {
    var log = fmt.logger(usbjtag.tx())
    let _ = spawn osi.run()
    log.info("ble: starting the controller")
    let hci = match esp_ble.start() {
        Ok(h) => h,
        Err(e) => {
            match e {
                esp_ble.Error.NoRadio => log.info("ble: no radio (the stub PHY)"),
                esp_ble.Error.Init(r) => log.info("ble: btdm_controller_init gave {}", r),
                _ => log.info("ble: start failed"),
            }
            log.info("ble: heap {} bytes used, {} at most", osi.heap_used(), osi.heap_peak())
            loop {
                await timeout_wait(1.s())
            }
        }
    }
    log.info("ble: controller up")
    var adv = match await ble.advertiser(hci) {
        Ok(a) => a,
        Err(_) => loop {
            await timeout_wait(1.s())
        },
    }
    var frame: [u8; 2] = [0; 2]
    let _ = await adv.advertise(b"mote-temp", &frame, 1.s())
    loop {
        await timeout_wait(1.s())
    }
}
