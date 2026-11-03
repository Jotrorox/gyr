// mote: check --comptime
// Patterns, Option/Result methods, compound assignment, string escapes
// and enum payloads, all evaluated at compile time.
enum Shape { Dot, Circle(u8), Rect(u8, u8) }

struct Counter { n: u16 }

fn bump(c: &mut Counter, by: u16) { c.n += by }

fn classify(x: u8) -> u8 {
    match x {
        0 | 1 => 10,
        2..10 => 20,
        _ => 30,
    }
}

fn head_tail(xs: &[u8]) -> u16 {
    match xs {
        [] => 0,
        [a] => a as u16,
        [a, .., z] => (a as u16) * 100 + z as u16,
    }
}

fn area(s: Shape) -> u16 {
    match s {
        Shape.Dot => 0,
        Shape.Circle(r) => 3 * (r as u16) * (r as u16),
        Shape.Rect(w, h) => (w as u16) * (h as u16),
    }
}

fn parse_digit(c: u8) -> Result<u8, u8> {
    if c >= b'0' && c <= b'9' { Ok(c - b'0') } else { Err(c) }
}

fn sum_digits(s: &[u8]) -> u16 {
    var total: u16 = 0
    for c in s {
        match parse_digit(c) {
            Ok(d) => { total += d as u16 }
            Err(_) => { total += 0 }
        }
    }
    total
}

fn countdown() -> u16 {
    var n: u16 = 100
    n -= 7
    n *= 2
    n /= 3
    n %= 50
    n <<= 2
    n >>= 1
    n |= 1
    n &= 0xFF
    n ^= 3
    n
}

fn counted() -> u16 {
    var c = Counter { n: 1 }
    bump(&mut c, 41)
    c.n
}

fn tuple_set() -> (u8, u8) {
    var t: (u8, u8) = (1, 2)
    t.1 = 9
    t
}

fn options() -> [u8; 4] {
    let a: Option<u8> = Some(4)
    let b: Option<u8> = None
    let r: Result<u8, u8> = parse_digit(b'7')
    let e: Result<u8, u8> = parse_digit(b'x')
    [a.unwrap_or(0), b.unwrap_or(5), r.unwrap_or(0), e.unwrap_or(1)]
}

fn full_push() -> u8 {
    var xs: [u8; ..2] = []
    xs.push(1)
    xs.push(2)
    xs.len() as u8
}

const CLASSES: [u8; 3] = [classify(1), classify(5), classify(200)]
const HT: [u16; 3] = [head_tail(&[]), head_tail(&[7]), head_tail(&[1, 2, 3, 4])]
const AREAS: [u16; 3] = [area(Shape.Dot), area(Shape.Circle(2)), area(Shape.Rect(3, 4))]
const DIGITS: u16 = sum_digits(b"a1b2c39")
const COUNTDOWN: u16 = countdown()
const COUNTED: u16 = counted()
const TUPLE: (u8, u8) = tuple_set()
const OPTS: [u8; 4] = options()
const FULL: u8 = full_push()
const SHAPE: Shape = Shape.Rect(5, 6)
const ESCAPED: [u8; 6] = "\t\n\x41\u{42}\\\""
