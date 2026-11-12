// mote: check
// What a growing array cannot be (docs/stacks.md §2): a copy of another,
// assigned, passed by value; a function returning one returns one local,
// and its call initialises a local.
// error@+1: a growing array is passed by reference: write 'xs: &mut [u8; >..]'
fn by_value(xs: [u8; >..]) {}

fn two() -> [u8; >..] {
    var a: [u8; >..] = []
    var b: [u8; >..] = []
    a.push(1)
    // error@+1: 'two' returns a growing array, which is built in place in its caller's variable: every return gives the same local, declared in its outer block
    if a.len() > 3 { return b }
    a
}

// error@+1: an async fn cannot return a growing array: its result would live in its task's state, not on a data stack
async fn later() -> [u8; >..] {
    var r: [u8; >..] = []
    r
}

fn main() {
    var x: [u8; >..] = [1, 2]
    // error@+1: a growing array starts empty ([]), from a literal, or from a call that returns one; 'y' cannot be a copy of another value
    var y: [u8; >..] = x
    // error@+1: a growing array is not assigned: 'x' grows with push and shrinks at the end of its scope (or with pop and clear)
    x = [3]
    let z = two()
    y.push(z[0])
    by_value(y)
    // error@+1: the growing array 'two' returns is built in place in a local: initialise one with it (var xs = two(...))
    let n = two().len()
    let _ = later()
}
