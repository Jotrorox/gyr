// mote: check
// What the walk follows besides calls (docs/calls.md §5): a function
// value (twice runs halve where twice is expanded, inside quarter), a
// trait bound's method (through may run get_one of any type with one, so
// it is on the chain), a generic member (all its instances), and a
// member nothing calls (spare: nothing to escape).
enum E { Odd, Zero }

fn twice(f: fn(u8) -> u8, x: u8) -> u8 {
    f(f(x))
}

fn halve(x: u8) -> u8 {
    if x % 2 == 1 {
        return E.Odd from quarter
    }
    x / 2
}

fn quarter(x: u8) -> Result<u8, E> {
    Ok(twice(halve, x))
}

trait Src {
    fn get_one(&self) -> u8
}

struct Strict {
    v: u8,
}

fn get_one(s: &Strict) -> u8 {
    if s.v == 0 {
        return E.Zero from read_all
    }
    s.v
}

fn through<S: Src>(s: &S) -> u8 {
    s.get_one()
}

fn first<T>(xs: &[T]) -> T {
    if xs.len() == 0 {
        return E.Zero from read_all
    }
    xs[0]
}

fn read_all(a: &Strict, xs: &[u16]) -> Result<u16, E> {
    Ok(a.get_one() as u16 + through(a) as u16 + first(xs))
}

fn spare(s: &Strict) -> u8 {
    get_one(s)
}

fn main() {
    let q = quarter(8)
    let s = Strict { v: 1 }
    let r = read_all(&s, &[1, 2])
}
