// mote: check --deps --locked --target rp2040
// The RP2040 (tier 2, programs = pio) takes the driver the ATtiny85
// refuses (caps/) and a tier 1 package, with its dependencies locked
// (docs/deps.md §5, §7).
use drivers.pixels
use big

static var N: u8 = 0

fn main() -> never {
    N = pixels.count() + big.size()
    loop {}
}
