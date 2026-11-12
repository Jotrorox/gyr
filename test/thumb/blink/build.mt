// mote: build --target rp2040 -o /dev/null
// mote build's one-line bar for a Cortex-M part (docs/thumb.md §11): flash,
// static RAM and the stack top (the bound is n/a until mote stack knows
// Thumb).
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
