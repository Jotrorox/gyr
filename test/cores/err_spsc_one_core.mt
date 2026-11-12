// mote: check --target atmega328p
// sync needs a part with two cores (docs/cores.md §4): REQUIRES "cores".
// error@+1: sync cannot be used on the atmega328p: it needs cores, and the atmega328p does not have cores (its CAPS, docs/manifest.md §17)
use sync.Spsc

static q: shared Spsc<u32, 4> = Spsc.new()

fn main() -> never {
    loop {}
}
