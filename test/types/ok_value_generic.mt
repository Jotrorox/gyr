// mote: check
// A generic parameter bounded by an integer type is a value (docs/bytes.md
// §6.2): it sizes arrays, and in a body it is a constant of the instance.
// A call tells it from an argument's array length, from explicit
// arguments, or by name, as doc.pdf's `bytes.Framed(rx, max = 32)` does.
struct Buf<T, N: usize> { items: [T; ..N + 1], cap: usize }

fn empty<T, N: usize>() -> Buf<T, N> { Buf { items: [], cap: N + 1 } }

fn twice<N: usize>(a: [u8; N]) -> [u8; ..2 * N] {
    var out: [u8; ..2 * N] = []
    for _ in 0..2 {
        for x in a { out.push(x) }
    }
    out
}

fn named<M: usize>(start: u8) -> [u8; M] { [start; M] }

fn use_them() -> usize {
    let a: [u8; 3] = [1, 2, 3]
    let t = twice(a)
    let b: Buf<u8, 4> = empty()
    let c = empty<u16, 2>()
    let d = named(7, M = 5)
    let e: [u8; ..6] = twice<3>(a)
    t.len() + b.cap + c.cap + d.len() + e.len()
}
