// mote: check --std ../../std --target esp32c3 --exec full
// The blob OS layer type-checks on the ESP32-C3 (docs/blob_osi.md).
use hal.arch.riscv.esp_osi as osi

async fn main() {
    let _ = osi.register()
    let _ = spawn osi.run()
}
