// mote: flash --target attiny85 --dry-run --programmer uf2
// An AVR part's manifest has no UF2: the uf2 programmer is refused (docs/
// flash.md §9).
fn main() -> never {
    loop {}
}
