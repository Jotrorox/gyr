// mote: check
// A path dependency of test/deps/app (docs/deps.md §8), with a dependency
// of its own, relative to this package's mote.toml.
use gauge

pub fn read() -> u8 {
    gauge.level() + 1
}
