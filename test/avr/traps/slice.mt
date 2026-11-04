// mote: check --target attiny85
// A slice whose end passes the length traps with reason 4 (docs/avr.md §6.4, §7); slice.run.sim checks the reason in the
// reserved word's high byte.
static var hi: usize = 9
static var r: usize = 0

fn main() -> never {
    let xs: [u8; 8] = [0; 8]
    r = xs[2..hi].len()
    loop {}
}
