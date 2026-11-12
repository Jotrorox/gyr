// mote: build --target rp2040 --asm
// A blink with no HAL (docs/thumb.md §13): GPIO25, the Pico's LED, out of
// reset, given to the SIO, its output enabled, then flipped every 100 us
// by a counted delay from the clock. Each field write of a register with
// atomic aliases is one store to its set or clear alias (RESETS_RESET's
// two fields: one str of 0x120 to RESETS_RESET + 0x3000), and the SIO's
// set and xor registers are plain stores. blink.run.sim runs it and sees
// the pin toggle in the VCD.
fn main() -> never {
    RESETS_RESET.io_bank0 = 0
    RESETS_RESET.pads_bank0 = 0
    while RESETS_RESET_DONE.io_bank0 == 0 {}
    IO_BANK0_GPIO25_CTRL.funcsel = 5
    SIO_GPIO_OE_SET = 1 << 25
    loop {
        SIO_GPIO_OUT_XOR = 1 << 25
        100.us().spin()
    }
}
