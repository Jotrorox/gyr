// mote: build --target rp2040 --asm --sim
// Delays (docs/thumb.md §6.8) at the configured 125 MHz: 24 ns is three
// nops; 1 us (125 cycles) a movs count and subs ; bne, its last two
// cycles a b to the next instruction; 100 us (12500) the count from a
// literal and a nop; a duration computed at run time calls __spin. Between them GPIO25 flips; delay.run.sim times the edges.
static var us: u64 = 20000

fn flip() {
    SIO_GPIO_OUT_XOR = 1 << 25
}

fn main() {
    RESETS_RESET.io_bank0 = 0
    while RESETS_RESET_DONE.io_bank0 == 0 {}
    IO_BANK0_GPIO25_CTRL.funcsel = 5
    SIO_GPIO_OE_SET = 1 << 25
    flip()
    24.ns().spin()
    flip()
    1.us().spin()
    flip()
    100.us().spin()
    flip()
    us.ns().spin()
    flip()
}
