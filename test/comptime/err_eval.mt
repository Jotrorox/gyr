// mote: check
// Errors while evaluating. Each stops its own evaluation only, names what
// went wrong where it went wrong, and a note names the constant.
fn add(a: u8, b: u8) -> u8 {
    // error@+1: arithmetic overflow: 200 + 100 does not fit in u8
    a + b
}

fn at(xs: [u8; 4], i: usize) -> u8 {
    // error@+1: index 4 is out of bounds for an array of length 4
    xs[i]
}

fn down(n: u32) -> u32 {
    // error@+1: comptime calls nest deeper than 200; does 'down' recurse without end?
    down(n + 1)
}

fn shift(s: u8) -> u16 {
    let one: u16 = 1
    // error@+1: shift by 16 is too far for u16
    one << s
}

extern fn tick() -> u8

static COUNTER: u8 = 0

const OVF: u8 = add(200, 100)
const OOB: u8 = at([1, 2, 3, 4], 4)
const DEEP: u32 = down(0)
const FAR: u16 = shift(16)
// error@+1: division by zero
const DIV: u8 = 10 / (5 - 5)
// error@+1: 300 does not fit in u8
const LANDS: u8 = 200 + 100
// error@+1: function 'tick' has no body here and cannot run at compile time
const EXT: u8 = tick()
// error@+1: static 'COUNTER' is not known at compile time; only constants are
const STAT: u8 = COUNTER + 1
const A: u8 = B + 1
// error@+1: the value of constant 'A' depends on itself
const B: u8 = A + 1

fn f(n: u8) -> u8 {
    // error@+1: parameter 'n' is not known at compile time
    comptime (n + 1)
}
