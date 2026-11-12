// mote: check
// ram >= 1.2 KB against the ATtiny85's 512 bytes (docs/deps.md §7).
// error@+1: package 'roomy' cannot be used on the attiny85: it requires ram >= 1.2 KB, and the attiny85 has ram = 512 B (it has: ram = 512 B, flash = 8 KB, exact-timing, cores = 1)
use roomy

fn main() -> never {
    loop {}
}
