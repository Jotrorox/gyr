// mote: check
// A parameter may have a default, a value the call fills in when it
// leaves the parameter out (docs/exec.md §2): doc.pdf's pcint.enable(btn)
// and pcint.enable(btn, edge = falling) call one function. The default's
// names are those of the function's module.
const TWO: u8 = 2

fn add(a: u8, b: u8 = TWO, c: u8 = 0) -> u8 { a + b + c }

fn main() {
    let x = add(1)
    let y = add(1, c = 4)
    let z = add(1, 2, 3)
}
