// mote: check --target atmega328p
// USART0 of the ATmega328P, whose registers do not all reset to 0: the
// session regs.lsp hovers over them (docs/lsp.md §6).
fn send(b: u8) {
    while UCSR0A.udre0 == 0 {}
    UDR0 = b
}

fn main() -> never {
    UCSR0C = 0x06
    loop {
        send(0x55)
    }
}
