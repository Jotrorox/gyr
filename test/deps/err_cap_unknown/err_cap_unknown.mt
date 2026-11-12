// mote: check
// A requires entry that is no capability, and a trait hal.traits does not
// have: errors whatever the part, both at typo's mote.toml, line 4
// (docs/deps.md §7).
// error@4: unknown capability 'programz' in [package] requires (docs/deps.md §7 lists them)
// error@4: unknown trait 'hal.NoSuchBus' in [package] requires: hal.traits has no trait NoSuchBus
use typo

fn main() -> never {
    loop {}
}
