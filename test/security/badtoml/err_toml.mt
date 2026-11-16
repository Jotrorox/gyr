// mote: check
// mote.toml's [security] gives mpu a value it does not know and a key it
// does not have (docs/security.md §1).
fn main() -> never {
    loop {}
}
