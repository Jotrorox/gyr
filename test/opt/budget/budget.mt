// mote: size -v --target attiny85
// An instance whose size passes [build] mono_budget (12 bytes here) is
// warned about by name, at its function, and the build goes on: a warning
// is not an error. The size is the instance's bytes from the AVR backend
// (docs/passes.md §3, docs/avr.md §11). small<u8> stays under the budget;
// a plain function is never measured, however large. -v shows the
// backend's sizes of the instances (avr: sizes) and each function's frame.
fn small<T: Int>(a: T) -> T { a }

fn big<T: Int>(xs: &[T]) -> T {
    var s: T = 0
    for x in xs {
        if x > s { s = x }
    }
    s
}

fn plain(a: u8, b: u8, c: u8) -> u8 { a +% b +% c +% a +% b +% c +% a +% b +% c +% a +% b }

fn main() -> never {
    let xs: [u16; 2] = [1, 2]
    let m = big(&xs)
    let s = small(1 as u8)
    let p = plain(1, 2, 3)
    loop {}
}
