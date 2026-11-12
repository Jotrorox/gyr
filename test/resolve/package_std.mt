// mote: check --std ../../std --target attiny85
// The standard library's SHT40 driver, a package (std/drivers/sht40:
// mote.toml, src/sht40.mt), reached both ways (docs/drivers.md §1).
use sht40
use drivers.sht40 as again

fn main() -> never {
    let a: u8 = sht40.ADDR
    let b: u8 = again.ADDR
    loop {}
}
