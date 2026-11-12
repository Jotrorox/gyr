// mote: check --std ../../../std --target rp2040
// Requirements that are no capability, or are written wrongly, are errors
// whatever the part (docs/deps.md §7); "usb | radio" is met by the
// RP2040's usb.
use odd

fn main() {
    let n = odd.one()
}
