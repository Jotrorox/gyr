// mote: device list --std ../../../std
// mote device list with a program (docs/manifest.md §18): every device
// with its capabilities, and whether the program checks on it; here the
// fast package (tier 2) fits only the RP2040 and the RP2350.
use fast

fn main() {
    let n = fast.lanes()
}
