// mote: check
// A trailing block is the last, function-typed argument.
fn map(x: i16, f: fn(i16) -> i16) -> i16 { f(x) }
fn g() -> i16 {
    let d = map(3) { x => x * 2 }
    map(d) { y => y - 1 }
}
