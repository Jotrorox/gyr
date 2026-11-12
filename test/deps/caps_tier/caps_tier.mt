// mote: check
// tier = 1 is the preset (docs/deps.md §7): the ATtiny85 lacks it.
// error@+1: package 'big' (tier 1) cannot be used on the attiny85: tier 1 needs ram >= 1 KB, softfloat, datastacks, and the attiny85 lacks ram >= 1 KB, softfloat, datastacks (it has: ram = 512 B, flash = 8 KB, exact-timing, cores = 1)
use big

fn main() -> never {
    loop {}
}
