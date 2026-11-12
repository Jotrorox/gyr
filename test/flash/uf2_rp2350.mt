// mote: flash --target rp2350 --dry-run --drive rp2350drive
// The RP2350's UF2 file (docs/flash.md §9, docs/thumb.md §2.1): family
// 0xe48bff59, its first block the vector table with the IMAGE_DEF block
// after it (no second stage), checked against the drive's INFO_UF2.TXT
// (Board-ID: RP2350) and copied (--dry-run: not).
fn main() -> never {
    loop {}
}
