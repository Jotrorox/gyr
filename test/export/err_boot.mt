// mote: build --lib --target rp2040 -o libx.a
// The boot record is the trap word the image's startup checks
// (docs/export.md §2).
use hal.cpu

pub extern "C" fn mote_boot() -> u16 {
    // error@+1: build --lib: hal.cpu.boot() reads the trap word the image's startup checks, and a library has none (docs/export.md §2)
    cpu.boot()
}
