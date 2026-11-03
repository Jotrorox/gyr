// mote: check --comptime
// Every kind of comptime value, and the statements that make them.
struct Point { x: i16, y: i16 }
struct Cfg { n: u8, label: Option<u8> }
enum Shape { Dot, Circle(u16), Rect { w: u8, h: u8 } }

fn fib(n: u32) -> u32 {
    if n < 2 { n } else { fib(n - 1) + fib(n - 2) }
}

fn area(s: Shape) -> u16 {
    match s {
        Shape.Dot => 0,
        Shape.Circle(r) => 3 * r * r,
        Shape.Rect { w, h } => (w as u16) * (h as u16),
    }
}

fn first_even(xs: &[u8]) -> Option<u8> {
    for x in xs {
        if x % 2 == 0 {
            return Some(x)
        }
    }
    None
}

fn sum_until(limit: u32) -> u32 {
    var total: u32 = 0
    var i: u32 = 0
    loop {
        i += 1
        if i == 3 { continue }
        if i > limit { break }
        total += i
    }
    total
}

fn collatz(start: u32) -> u32 {
    var n: u32 = start
    var steps: u32 = 0
    while n != 1 {
        n = if n % 2 == 0 { n / 2 } else { 3 * n + 1 }
        steps += 1
    }
    steps
}

fn swap(p: &mut Point) {
    let t = p.x
    p.x = p.y
    p.y = t
}

fn swapped(p: Point) -> Point {
    var q = p
    swap(&mut q)
    q
}

fn parse(s: &[u8]) -> Result<u16, u8> {
    var v: u16 = 0
    for c in s {
        if c < b'0' || c > b'9' { return Err(c) }
        v = v * 10 + ((c - b'0') as u16)
    }
    Ok(v)
}

fn twice(s: &[u8]) -> Result<u16, u8> {
    let v = parse(s)?
    Ok(v * 2)
}

fn stack() -> [u8; ..4] {
    var s: [u8; ..4] = []
    s.push(1)
    s.push(2)
    s.push(3)
    let _ = s.pop()
    s
}

fn buffer(N: usize) -> type { [u8; N] }

const FIB: u32 = comptime fib(20)
const AREAS: [u16; 3] = [area(Shape.Dot), area(Shape.Circle(4)), area(Shape.Rect { w: 3, h: 5 })]
const EVEN: Option<u8> = first_even(&[3, 5, 8, 9])
const NO_EVEN: Option<u8> = first_even(&[1, 3])
const SUM: u32 = sum_until(5)
const COLLATZ: u32 = collatz(27)
const P: Point = swapped(Point { x: -1, y: 7 })
const CFG: Cfg = Cfg { n: 3 }
const PARSED: Result<u16, u8> = twice("123")
const BAD: Result<u16, u8> = twice("1x3")
const STACK: [u8; ..4] = stack()
const TUPLE: (u8, bool) = (7, !false)
const NUMS: [u8; 4] = [10, 20, 30, 40]
const SLICE: [u8] = NUMS[1..3]
const TEXT = "tab\there \"quoted\""
const BYTE: u8 = b'A'
const T: type = buffer(4)
const LEN: usize = [1, 2, 3].len()
const BLINK: Duration = 500.ms()
const VREF: Voltage = 3.3.v()
const HALF: Duration = 1.5.ms()
const MIXED: u16 = comptime {
    let a: u16 = 40
    let (b, c) = (1, 2)
    a + b + c
}

fn main() {
    let x = comptime fib(10)
    let y: u8 = comptime (LEN as u8) * 2
}
