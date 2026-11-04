// mote: build --target attiny85 --asm
// doc.pdf's checked `+` on a u8 that grows past 255 traps with reason 1
// (docs/avr.md §6.4, §7). The check is the add's own carry: `subi r24,
// 0xCE` adds 50, and no borrow out of it means the sum overflowed, so
// `brcs` skips the trap call. The pins read 0, so the sixth add passes
// 255; add8.run.sim checks the reason in the reserved word.
fn main() -> never {
    var x = PINB as u8
    loop {
        x = x + 50
        PORTB = x
    }
}
