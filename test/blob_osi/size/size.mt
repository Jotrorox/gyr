// mote: size --std ../../../std
// The ESP32-C3's BLE controller in an image (docs/blob_osi.md §2): every
// linked object of Espressif's archives and of the layer's C half on a
// line, the 48 KB [c] blob_heap on its own, and the bar counting them.
// fn main hands the controller its OS table and initialises it; no
// executor runs (the C3's interrupts wait for Phase 3 task 56b).
use hal.arch.riscv.esp_osi as osi

extern "C" {
    fn btdm_controller_init(cfg: *mut u8) -> i32
}

// esp_bt_controller_config_t's bytes (hal.arch.riscv.esp_ble fills one)
static var CFG: [u8; 96] = [0; 96]

fn main() -> never {
    let _ = osi.register()
    let _ = btdm_controller_init(&mut CFG[0])
    loop {}
}
