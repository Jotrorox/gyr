// mote: size --std ../../../std --why hal.arch.riscv.esp_osi.mote_osi_queue_slot
// The controller linked: no symbol left undefined, and each callback of
// the layer kept because the C half calls it by its name.
use hal.arch.riscv.esp_osi as osi

extern "C" {
    fn btdm_controller_init(cfg: *mut u8) -> i32
}

async fn main() {
    let _ = osi.register()
    let _ = spawn osi.run()
}
