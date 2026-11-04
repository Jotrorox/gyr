// mote: check
// A block written without parameters takes its one parameter as `it`;
// a block for a function that passes nothing has none.
fn apply(x: u8, f: fn(u8) -> u8) -> u8 { f(x) }
fn twice(f: fn()) {
    f()
    f()
}

fn main() {
    let y: u8 = apply(3) { it +% 1 }
    let z: u8 = apply(y) { v => v *% 2 }
    twice() { let w: u8 = z }
}
