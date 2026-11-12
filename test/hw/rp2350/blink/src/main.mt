// mote: flash --dry-run --drive ../../../../flash/rp2350drive
// Blink on the Pico 2's LED (GPIO25) without a HAL, as the Pico's
// test/hw/rp2040/blink: IO_BANK0 and PADS_BANK0 out of reset, GPIO25's
// pad out of isolation and given to the SIO, its output enabled, then
// flipped every 500 ms by a counted delay at 150 MHz. This case is what
// `mote flash test/hw/rp2350/blink` would do without the board
// (docs/flash.md §9): the image (the vector table, the IMAGE_DEF block,
// the program) and its bar, the UF2 file's block table read back
// (family 0xe48bff59), and the copy to the drive, which
// ../../../../flash/rp2350drive stands for here. test/hw/rp2350/blink.sh
// flashes it on a Pico 2 (test/hw/README.md).
fn main() -> never {
    RESETS_RESET.io_bank0 = 0
    RESETS_RESET.pads_bank0 = 0
    while RESETS_RESET_DONE.io_bank0 == 0 {}
    PADS_BANK0_GPIO25.iso = 0
    IO_BANK0_GPIO25_CTRL.funcsel = 5
    SIO_GPIO_OE_SET = 1 << 25
    loop {
        SIO_GPIO_OUT_XOR = 1 << 25
        500.ms().spin()
    }
}
