// mote: check --std ../../../std --target rp2040
// Constants that do not fit a field, or set a register's reserved bits
// (docs/manifest.md §3, rule 3), on the RP2040's 32-bit registers.
fn main() {
    // error@+1: 32 does not fit in the 5-bit field 'IO_BANK0_GPIO25_CTRL.funcsel'
    IO_BANK0_GPIO25_CTRL.funcsel = 32
    // error@+1: 64 does not fit in the 6-bit field 'PLL_SYS_CS.refdiv'
    PLL_SYS_CS.refdiv = 64
    // error@+1: 0x40000000 sets reserved bits of 'SIO_GPIO_OUT' (mask 0xC0000000); write 0 there
    SIO_GPIO_OUT = 1 << 30
    // error@+1: 0x10000 sets reserved bits of 'UART0_IBRD' (mask 0xFFFF0000); write 0 there
    UART0_IBRD = 0x10000
    // error@+1: 4096 does not fit in the 12-bit field 'PLL_SYS_FBDIV_INT.fbdiv_int'
    PLL_SYS_FBDIV_INT.fbdiv_int = 4096
}
