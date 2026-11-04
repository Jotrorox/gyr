// mote: size -v --target attiny85
// With -v the backend reports after the passes (docs/avr.md §11): the
// bytes of each instance, and each function's address, size and frame.
fn pick<T: Int>(a: T, b: T) -> T { if a > b { a } else { b } }

static var x: u8 = 3
static var y: u16 = 4

fn main() -> never {
    x = pick(x, 5)
    y = pick(y, 6)
    loop {}
}
