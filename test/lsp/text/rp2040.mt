// mote: check --target rp2040
// UART0 and PLL_SYS of the RP2040, 32-bit registers with fields that do
// not all reset to 0: the session rp2040.lsp hovers over them and breaks
// an access rule (docs/lsp.md §6).
fn uart_on() {
    RESETS_RESET.uart0 = 0
    while RESETS_RESET_DONE.uart0 == 0 {}
    UART0_CR = 0x301
    while PLL_SYS_CS.lock == 0 {}
}

fn main() -> never {
    uart_on()
    loop {}
}
