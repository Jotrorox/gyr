// mote: check --std ../../../std --target esp32c3
// The ESP32-C3 has a radio and the SHA accelerator (its ACCEL): a package
// that requires accel.sha fits it (docs/deps.md §7, docs/manifest.md §17).
use crypto

fn main() {
    let n = crypto.digest_len()
}
