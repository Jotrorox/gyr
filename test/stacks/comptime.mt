// mote: size --stacks
// comptime code may use growing arrays (docs/stacks.md §2): the
// interpreter keeps them as values of its own, and a function only
// comptime runs reaches no entry point, so the program needs no data
// stack for it. main's own array is on the one stack the program has.
fn table(n: u8) -> [u8; 8] {
    var xs: [u8; >..] = []
    for i in 0..8 { xs.push(i * n) }
    var out: [u8; 8] = [0; 8]
    for i in 0..8 { out[i] = xs[i] }
    out
}

const T: [u8; 8] = comptime table(3)

fn main() {
    var copy: [u8; >..] = []
    for t in T { copy.push(t) }
    assert(copy[7] == 21)
    assert(copy.len() == 8)
}
