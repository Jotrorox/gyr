// mote: size --checks
// The checks the range analysis cannot prove remain (docs/passes.md §5),
// and `mote size --checks` lists each with its location, kind, function
// and why: the index and the intervals found. One of each kind, a
// slice's start and end, a signed division whose divisor may be -1 (so
// MIN / -1 overflows), and a generic function's check per instance. There is no main (library mode), so no parameter is known.
fn at(a: &[u8; 16], i: u8) -> u8 { a[i] }
fn window(xs: &[u8], lo: usize, hi: usize) -> &[u8] { &xs[lo..hi] }
fn add(a: u16, b: u16) -> u16 { a + b }
fn negate(x: i8) -> i8 { -x }
fn ratio(a: i8, b: i8) -> i8 { if b < 0 { a / b } else { 0 } }
fn shift(x: u8, n: u8) -> u8 { x << n }
fn twice<T: Int>(x: T) -> T { x * 2 }
fn both(a: u8, b: i16) -> u8 { twice(a) +% twice(b) as u8 }
