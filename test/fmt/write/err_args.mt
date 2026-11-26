// mote: check
// The arguments of a format string are checked against it (docs/fmt.md
// §9.2): as many as it has placeholders, each of a type the formatter
// has a conversion for.
use fmt

struct Pair { a: u8, b: u8 }

fn main() {
    var b: [u8; 16] = [0; 16]
    let v: u16 = 7
    let p = Pair { a: 1, b: 2 }
    let s: Str = "text"
    let wide: q<32, 32> = 1.5
    // error@+1: the format string has 2 placeholders, and the call gives 1 argument
    let a = fmt.write(&mut b, "{} {}", v)
    // error@+1: the format string has 0 placeholders, and the call gives 1 argument
    let c = fmt.write(&mut b, "none", v)
    // error@+1: format argument 1 is Pair; the buffer formatter takes u8 .. u64, i8 .. i64, usize, bool, q<I,F> of 8, 16 or 32 bits, f32, f64, and u8 arrays and slices (a string)
    let d = fmt.write(&mut b, "{}", p)
    // error@+1: the type of format argument 2 is not known: give it one, as in (5 as u16)
    let e = fmt.write(&mut b, "{} {}", v, 5)
    // error@+1: format argument 1 is Str; the buffer formatter takes u8 .. u64, i8 .. i64, usize, bool, q<I,F> of 8, 16 or 32 bits, f32, f64, and u8 arrays and slices (a string)
    let f = fmt.write(&mut b, "{}", s)
    // error@+1: format argument 1 is q<32,32>; the buffer formatter takes u8 .. u64, i8 .. i64, usize, bool, q<I,F> of 8, 16 or 32 bits, f32, f64, and u8 arrays and slices (a string)
    let g = fmt.write(&mut b, "{}", wide)
    // error@+1: format argument 1 is given by name; the arguments of a format string go by position
    let h = fmt.write(&mut b, "{}", x = v)
    // error@+1: expected &mut [u8], found u16
    let i = fmt.write(v, "{}", v)
}
