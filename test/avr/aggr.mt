// mote: size --sim --target attiny85
// Aggregates in memory (docs/avr.md §6.2): fields and elements of every
// size (including 3- and 5-byte elements, whose index is multiplied by
// shifts and adds), slices, [T; ..N] with push, pop and clear, [v; N]
// fills, struct copies (unrolled and looped), enums with payloads, Option
// and Result, the null niche of Option<&T>, and flash data read with lpm.
// aggr.run.sim expects every check to pass.
static var k: usize = 2
static var seven: u8 = 7

static var checks: u8 = 0
static var fails: u8 = 0

fn check(ok: bool) {
    checks = checks +% 1
    if !ok { fails = fails +% 1 }
}

struct Rgb { r: u8, g: u8, b: u8 }
struct Rec { id: u8, v: u32 }
struct Big { data: [u8; 260], last: u8 }
enum Shape { Dot, Circle(u8), Rect { w: u8, h: u16 } }

const BIG: Big = Big { data: [7; 260], last: 1 }
const TABLE: [u16; 5] = [10, 200, 3000, 40000, 5]
const COLORS: [Rgb; 3] = [Rgb { r: 1, g: 2, b: 3 }, Rgb { r: 4, g: 5, b: 6 }, Rgb { r: 7, g: 8, b: 9 }]

fn sum(xs: &[u8]) -> u16 {
    var t: u16 = 0
    for x in xs { t = t + x as u16 }
    t
}

fn area(s: &Shape) -> u16 {
    match s {
        Shape.Dot => 0,
        Shape.Circle(r) => (r as u16) * 3,
        Shape.Rect { w, h } => w as u16 * h,
    }
}

fn first(o: Option<&u8>) -> u8 {
    match o {
        Some(r) => r,
        None => 99,
    }
}

fn halve(x: u8) -> Result<u8, u8> {
    if x % 2 == 0 { Ok(x / 2) } else { Err(x) }
}

fn total(t: &flash [u16; 5]) -> u32 {
    var s: u32 = 0
    for v in t { s = s + v as u32 }
    s
}

fn main() {
    var a: [u8; 8] = [1, 2, 3, 4, 5, 6, 7, 8]
    a[k] = 30
    check(a[k] == 30 && a[3] == 4)
    check(sum(&a) == 63)
    check(sum(&a[k..6]) == 45)
    let s = &a[1..k + 3]
    check(s.len() == 4 && s[0] == 2)

    var cs: [Rgb; 4] = [Rgb { r: 0, g: 0, b: 0 }; 4]
    cs[k] = Rgb { r: 10, g: 20, b: 30 }
    check(cs[k].g == 20 && cs[k + 1].b == 0)
    check(COLORS[k].b == 9 && COLORS[k - 1].r == 4)

    var rs: [Rec; 3] = [Rec { id: 0, v: 0 }; 3]
    rs[k].v = 0x01020304
    rs[k].id = seven
    check(rs[k].v == 0x01020304 && rs[k].id == 7 && rs[0].v == 0)
    check(rs[0].id == 0 && rs[1].id == 0)   // [v; N] of a struct copies v's bytes

    check(TABLE[k] == 3000 && TABLE[k + 1] == 40000)
    check(total(&TABLE) == 43215)

    var q: [u16; ..6] = []
    q.push(100)
    q.push(200)
    q.push(300)
    check(q.len() == 3)
    let top = q.pop()
    check(top.unwrap_or(0) == 300 && q.len() == 2)
    q.clear()
    check(q.is_empty())

    var copy = BIG
    copy.data[259] = seven +% 1
    check(copy.data[0] == 7 && copy.data[259] == 8 && copy.last == 1)

    let d = Shape.Dot
    let c = Shape.Circle(seven)
    let r = Shape.Rect { w: 3, h: 1000 }
    check(area(&d) == 0 && area(&c) == 21 && area(&r) == 3000)

    check(first(Some(&a[0])) == 1 && first(None) == 99)
    check(halve(8).unwrap_or(0) == 4 && halve(seven).is_err())

    var text: u16 = 0
    for ch in "AVR" { text = text * 2 + ch as u16 }
    check(text == 4 * 65 + 2 * 86 + 82)
}
