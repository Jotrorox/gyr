// mote: size --unsafe --std ../../../std
// Every escape hatch of the ESP32-C3's BLE controller in an image
// (docs/cabi.md §8): the layer's extern functions and the 22 callbacks
// its C half calls by name, the linked objects, the 48 KB heap.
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
