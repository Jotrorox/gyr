// mote: check
// A path that is no directory, a directory without a mote.toml and one
// without a src/ (docs/deps.md §2); the errors are at mote.toml's lines,
// and no use is bound after them.
// error@2: dependency 'meter': '../nowhere' is not a directory (a path is relative to the mote.toml that lists it)
// error@3: dependency 'notoml' (../notoml) has no mote.toml: a dependency is a directory with a mote.toml and a src/, as a driver of the standard library (docs/drivers.md §1)
// error@4: dependency 'nosrc' (../nosrc/) has no src/ directory: a dependency is a directory with a mote.toml and a src/, as a driver of the standard library (docs/drivers.md §1)
use meter

fn main() -> never {
    loop {}
}
