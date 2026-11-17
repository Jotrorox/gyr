// mote: flash --dry-run --drive ../../../../flash/rp2350drive
// Blink on the Pico 2's LED (GPIO25) on its Hazard3 cores: the program of
// test/hw/rp2350/blink, word for word, built for the RP2350's RISC-V core
// section ([target] arch = "riscv", docs/manifest.md §24.10). This case is
// what `mote flash test/hw/rp2350-riscv/blink` would do without the board
// (docs/flash.md §9): the image (the startup, the IMAGE_DEF block saying
// RISC-V with its entry point, the program) and its bar, the UF2 file's
// block table read back (family 0xe48bff5a, the RISC-V one), and the copy
// to the RP2350 drive, which ../../../../flash/rp2350drive stands for
// here. test/hw/rp2350-riscv/blink.sh flashes it on a Pico 2
// (test/hw/README.md).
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
