// mote: check --std stdlib
// A driver package (docs/drivers.md §1): a directory with a mote.toml and
// a src/ is the module of its src/, by its name in drivers/ (`use meter`,
// doc.pdf's `use sht40`) and by its path there (`use drivers.meter`,
// "use drivers.x resolves to the stdlib copy"); both are one module.
use meter
use drivers.meter as same

pub fn total() -> u16 {
    let a: u8 = meter.ADDR
    let b: u8 = same.ADDR
    meter.read(a as u16) + same.read(b as u16)
}
