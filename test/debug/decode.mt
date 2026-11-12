// mote: debug --decode --target rp2350 UART0_CR=0x301 UART0_LCR_H=0x70 IO_BANK0_GPIO25_CTRL=0x5
// A register value decoded by field from the part's manifest (docs/debug.md
// §7.3): bits that are set, fields wider than three bits in hex too, and
// reserved bits shown only when they are not zero.
fn main() -> never {
    loop {}
}
