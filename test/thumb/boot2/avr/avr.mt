// mote: check
// [target] boot2 for a part whose manifest has no BOOT2 (an AVR part
// starts at its reset vector): one error (docs/manifest.md §16.6).
fn main() -> never {
    loop {}
}
