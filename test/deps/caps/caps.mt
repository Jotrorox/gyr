// mote: check
// The plan's case (task 44): a driver requiring programs is refused on
// the ATtiny85, with that word in the error (docs/deps.md §7).
// error@+1: package 'pixels' cannot be used on the attiny85: it requires programs, and the attiny85 does not have programs (it has: ram = 512 B, flash = 8 KB, exact-timing, cores = 1)
use drivers.pixels

fn main() -> never {
    loop {}
}
