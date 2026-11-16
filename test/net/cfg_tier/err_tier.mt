// mote: check
// std.net on a part that does not run the full executor (docs/net.md §1):
// the use is the error (docs/dma.md §7's REQUIRES), and nothing else is
// looked at. On a part with data stacks and too little else (the
// ATmega328P), the package's tier is: test/net/run.sh.
// error@+1: net cannot be used on the attiny85: it needs datastacks, and the attiny85 does not have datastacks (its CAPS, docs/manifest.md §17)
use net

fn main() {
    net.init([0x02, 0, 0, 0, 0, 0x01])
}
