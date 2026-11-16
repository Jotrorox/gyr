// mote: check --std ../../../std --target rp2040
// The RP2040 has no accelerator and no radio: accel.sha and radio are
// each an error at the use (docs/deps.md §7, docs/manifest.md §17).
use crypto

fn main() {
    let n = crypto.digest_len()
}
