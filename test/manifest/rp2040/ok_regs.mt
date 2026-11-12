// mote: check --std ../../../std --target rp2040
// The RP2040's registers (docs/manifest.md §16): 32-bit registers at
// 32-bit addresses, read and written as the Phase 1 rules say. A w1c
// register takes a whole write (TIMER_INTR = 1 clears alarm 0's flag), a
// w1s field a field write (NVIC_ISER.timer_irq_0 = 1), a wo register a
// whole write (SIO_GPIO_OUT_SET), and the startup's clock sequence
// type-checks against them (clock_init).
fn main() {
    clock_init()
    RESETS_RESET.io_bank0 = 0
    while RESETS_RESET_DONE.io_bank0 == 0 {}
    IO_BANK0_GPIO25_CTRL.funcsel = 5
    PADS_BANK0_GPIO25.od = 0
    SIO_GPIO_OE_SET = 1 << 25
    SIO_GPIO_OUT_SET = 1 << 25
    SIO_GPIO_OUT_XOR = 1 << 25
    let t = TIMER_TIMELR
    TIMER_ALARM0 = t + 1000
    TIMER_INTE.alarm_0 = 1
    NVIC_ISER.timer_irq_0 = 1
    TIMER_INTR = 1
    UART0_IBRD = 67
    UART0_FBRD = 52
    UART0_LCR_H.wlen = 3
    UART0_CR = 0x301
    if UART0_FR.txff == 0 {
        UART0_DR = 0x41
    }
    let st = SIO_FIFO_ST
    if st & 1 != 0 {
        let w = SIO_FIFO_RD
        SIO_FIFO_WR = w
    }
    SIO_FIFO_ST = 0x0C
    let lock = SIO_SPINLOCK0
    SIO_SPINLOCK0 = lock
}
