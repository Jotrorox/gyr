// mote: check
// A patched SHT40 driver: as a [deps] entry it shadows std/drivers/sht40
// (docs/deps.md §3), whose module has no `patched`.
pub fn patched() -> u8 {
    40
}
