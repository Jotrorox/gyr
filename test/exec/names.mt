// mote: check --target attiny85
// doc.pdf writes `input(pullup)`, `edge = falling`, `Mode.PowerDown` and
// `wake_on = [PCINT0]` with only `use hal.{gpio, pcint, power, timer}`:
// these are the device manifest's names, in scope through the device
// prelude after every other name (docs/manifest.md §1, §9). A name the
// program declares wins, so a name added to a manifest breaks nothing.
use hal.device.{Edge, Pull, Wake}

const UP: Pull = pullup
const DOWN_EDGE: Edge = falling
const SOURCE: Wake = PCINT0
const DEEPEST: Mode = Mode.PowerDown

fn main() {
    let change = 3             // the program's own `change`, not the manifest's
    let n = change + 1
}
