// mote: check --target attiny85
// An index past the length traps with reason 4, bounds (docs/avr.md §6.4, §7); bounds.run.sim checks the reason in the
// reserved word's high byte.
static var i: usize = 4
static var r: u8 = 0

fn main() -> never {
    let xs: [u8; 4] = [1, 2, 3, 4]
    r = xs[i]
    loop {}
}
