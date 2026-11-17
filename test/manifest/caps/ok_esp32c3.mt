// mote: check --std ../../../std --target esp32c3
// The ESP32-C3 has a radio (CAPS.radio, RADIO): a package that requires
// radio fits it (docs/deps.md §7, docs/manifest.md §17).
use crypto

fn main() {
    let n = crypto.digest_len()
}
