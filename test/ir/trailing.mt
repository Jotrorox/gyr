// mote: ir --after lower --verify
// Function values and trailing blocks are compile-time entities: a call
// of a function with a fn parameter is expanded in place (docs/ir.md §4),
// so the block's body runs inline and reads the caller's locals directly.
fn each(xs: &[u8], f: fn(u8)) {
    for x in xs { f(x) }
}

fn twice(x: u8, f: fn(u8) -> u8) -> u8 { f(f(x)) }

fn inc(x: u8) -> u8 { x +% 1 }

fn total(xs: &[u8]) -> u16 {
    var sum: u16 = 0
    each(xs) { x =>
        sum = sum +% x as u16
    }
    sum
}

fn named() -> u8 { twice(3, inc) }

fn first_big(xs: &[u8]) -> u8 {
    each(xs) { x =>
        if x > 100 { return x }
    }
    0
}
