// mote: flash --target rp2040 --dry-run --drive uf2drive
// mote flash on a part flashed by copy (docs/flash.md §9): the image built
// for the part, its second stage first, as UF2 blocks of 256 bytes from
// 0x10000000 with the RP2040's family, read back by the reader that checks
// every field and printed as its block table, then what would be copied
// where: uf2drive stands for the boot ROM's drive, its INFO_UF2.TXT naming
// the board RPI-RP2. Nothing is written.
fn main() -> never {
    SIO_GPIO_OE_SET = 1 << 25
    loop {
        SIO_GPIO_OUT_XOR = 1 << 25
        100.us().spin()
    }
}
