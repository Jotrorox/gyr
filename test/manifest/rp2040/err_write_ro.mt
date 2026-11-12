// mote: check --std ../../../std --target rp2040
// Writing what the RP2040 makes read-only (docs/manifest.md §3 on the
// registers of regs.mt): a read-only register, a read-only field.
fn main() {
    // error@+1: cannot write 'TIMER_TIMELR': the register is read-only
    TIMER_TIMELR = 0
    // error@+1: cannot write 'RESETS_RESET_DONE.uart0': the field is read-only
    RESETS_RESET_DONE.uart0 = 1
    // error@+1: cannot write 'XOSC_STATUS.stable': the field is read-only
    XOSC_STATUS.stable = 1
    // error@+1: cannot write 'SIO_GPIO_IN': the register is read-only
    SIO_GPIO_IN = 0
    // error@+1: cannot write 'PLL_SYS_CS.lock': the field is read-only
    PLL_SYS_CS.lock = 1
}
