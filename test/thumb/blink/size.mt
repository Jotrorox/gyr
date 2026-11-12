// mote: size --target rp2040
// The blink of task 25 (blink.mt), measured by mote size: the second
// stage (256 bytes, the boot ROM's, docs/thumb.md §2), the vector table
// (reset, NMI and HardFault: no vector is bound), the startup (the call of
// clock_init, then main follows), main, clock_init. This golden locks the
// number (the RP2350 blink, which has no second stage, must stay under
// 400 bytes, task 29).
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
