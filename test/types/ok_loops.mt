// mote: check
// loop is an expression; a loop with no break never ends.
fn f(xs: &[u8]) -> u8 {
    let v: u8 = loop { break 3 }
    var i: usize = 0
    while i < xs.len { i += 1 }
    v
}
fn main() -> never { loop {} }
