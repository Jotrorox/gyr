// mote: check
// if let and while let take patterns that can fail.
fn f(o: Option<u8>) -> u8 {
    if let Some(v) = o { v } else { 0 }
}
fn g(xs: &[u8]) -> u8 {
    var n: u8 = 0
    while let Some(v) = next(xs) { n +%= v }
    n
}
fn next(xs: &[u8]) -> Option<u8> { None }
