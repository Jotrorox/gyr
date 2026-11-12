// mote: check --deps
// A project with path dependencies (docs/deps.md §8): meter, meter's own
// gauge, and an sht40 that shadows std/drivers/sht40 for `use
// drivers.sht40` (the standard library's has no `patched`).
use drivers.sht40
use meter

static var LEVEL: u8 = 0

fn main() -> never {
    LEVEL = meter.read() + sht40.patched()
    loop {}
}
