// mote: check
// var parameters and var bindings may be assigned.
fn f(var n: u8) -> u8 {
    n +%= 1
    var m: u8 = n
    m = m +% 1
    m
}
