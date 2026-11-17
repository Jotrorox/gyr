// mote: stack --std ../../../std
// The stack of a program that initialises the ESP32-C3's BLE controller
// (docs/stack.md §13): each C call at its bound, the callbacks the C code
// may call on top, none below a #[c_leaf] function (docs/cabi.md §7).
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
