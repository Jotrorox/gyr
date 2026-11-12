// mote: check
// A directory with a src/ and no mote.toml: not a package, so not a
// dependency (docs/deps.md §2).
pub fn f() -> u8 {
    0
}
