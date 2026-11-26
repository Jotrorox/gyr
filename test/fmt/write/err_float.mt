// mote: check --target rp2350
// A float in a format call takes fmt.float's conversion, which the program
// imports (docs/fmt.md §11.3): without `use fmt.float` it is an error at
// the argument.
use fmt

fn show(t: f32) -> usize {
    var buf: [u8; 16] = [0; 16]
    // error@+1: format argument 1 is f32: formatting a float needs `use fmt.float` (docs/fmt.md §11.3)
    fmt.write(&mut buf, "{}", t).unwrap_or(0)
}
