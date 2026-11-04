// mote: ir -v --after checks
// What the range analysis proves (docs/passes.md §5), one function each;
// every check here is deleted except the ones the last three functions
// keep on purpose.
fn guarded(a: &[u8; 16], i: usize) -> u8 {
    if i < 16 { a[i] } else { 0 }
}
fn masked(a: &[u8; 16], i: usize) -> u8 { a[i & 15] }
fn by_byte(a: &[u16; 256], b: u8) -> u16 { a[b as usize] }
fn in_slice(xs: &[u8], i: usize) -> u8 {
    if i < xs.len { xs[i] } else { 0 }
}
fn widen(a: u8, b: u8) -> u16 { a as u16 + b as u16 }
fn halves(a: u8) -> u8 { a / 2 + a / 2 }
fn by_nonzero(a: u8, b: u8) -> u8 { a / (b | 1) }
fn if_nonzero(a: u8, b: u8) -> u8 { if b != 0 { a / b } else { 0 } }
fn positive(a: i8, b: i8) -> i8 { if b > 0 { a / b } else { 0 } }
fn shift(x: u8, n: u8) -> u8 { x << (n & 7) }
fn count_up(n: u8) -> u8 {
    var i: u8 = 0
    while i < 100 { i += 1 }
    i
}
fn queue_len() -> usize {
    var q: [u8; ..8] = []
    let r = q.push(1)
    q.len() * 2
}
fn signed_neg(x: i8) -> i8 {
    if x > -100 { -x } else { 0 }
}
// These keep their checks: nothing bounds them.
fn unguarded(a: &[u8; 16], i: usize) -> u8 { a[i] }
fn sum(a: u8, b: u8) -> u8 { a + b }
fn ratio(a: u8, b: u8) -> u8 { a / b }
