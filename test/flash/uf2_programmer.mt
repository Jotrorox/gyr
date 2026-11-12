// mote: flash --target rp2040 --dry-run --programmer stk500v1
// The RP2040 is flashed by copy; another programmer is refused (docs/
// flash.md §9).
fn main() -> never {
    loop {}
}
