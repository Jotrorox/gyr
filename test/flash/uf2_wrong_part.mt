// mote: flash --target rp2040 --dry-run --drive rp2350drive
// A drive whose INFO_UF2.TXT names another board (an RP2350's, Board-ID
// RP2350) is refused before anything is copied (docs/flash.md §9.2).
fn main() -> never {
    loop {}
}
