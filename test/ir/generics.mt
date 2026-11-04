// mote: ir --after lower --verify
// Each instantiation a lowered call reaches is a function of its own,
// named with its type arguments: sum<u8> and sum<i8> here (whose check_add
// differ, so pass mono keeps both). Type arguments are recomputed from
// the call's typed arguments, its result, or given explicitly.
struct Pair<T> { a: T, b: T }

fn sum<T: Int>(a: T, b: T) -> T { a + b }
fn zero<T: Int>() -> T { 0 }
fn first<T>(p: Pair<T>) -> T { p.a }
fn pair<T>(x: T) -> Pair<T> { Pair { a: x, b: x } }

fn f(x: u8, y: u8) -> u8 { sum(x, y) }
fn g(x: i8) -> i8 { sum(x, -1) }
fn h() -> u16 {
    let a = zero<u16>()
    let b: u16 = zero()
    a + b
}
fn k() -> u8 {
    let p: Pair<u8> = Pair { a: 1, b: 2 }
    let q = pair(7 as u16)
    first(p) +% first(q) as u8
}
