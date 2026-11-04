// mote: ir -v --after mono
// More of §3's merge rules:
// - swap<u8> and swap<i8> pass and return a Pair by address; their slots
//   and memory have the same representation, so they merge, and the
//   caller hands a Pair<i8> to swap<u8>;
// - inner<u8> and inner<i8> merge first; then outer<u8> and outer<i8>
//   call the same function and merge too (merging repeats);
// - half<u8> and half<i8> do not: `>>` is a logical shift for one and an
//   arithmetic shift for the other.
struct Pair<T> { a: T, b: T }

fn swap<T>(p: Pair<T>) -> Pair<T> { Pair { a: p.b, b: p.a } }
fn inner<T: Int>(a: T) -> T { a +% 1 }
fn outer<T: Int>(a: T) -> T { inner(a) *% 3 }
fn half<T: Int>(a: T) -> T { a >> 1 }

fn main() -> never {
    let p: Pair<u8> = Pair { a: 1, b: 2 }
    let q: Pair<i8> = Pair { a: -1, b: 2 }
    let s = swap(p)
    let t = swap(q)
    let x = outer(5 as u8) +% 1
    let y = outer(-5 as i8) +% 1
    let h = half(x)
    let g = half(y)
    loop {}
}
