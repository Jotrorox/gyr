// mote: ir --after lower --verify
// match tests each arm in order (get_tag and eq for variants, compares
// for literals and ranges) and binds payloads through `payload`; the last
// unguarded arm needs no test, since the match is exhaustive. A guard
// that fails goes on to the next arm.
enum Shape { Dot, Circle(u8), Rect { w: u8, h: u8 } }
const LIMIT: i16 = 85

fn area(s: Shape) -> u16 {
    match s {
        Shape.Dot => 0,
        Shape.Circle(r) if r > 10 => 300,
        Shape.Circle(r) => (r as u16) * (r as u16) * 3,
        Shape.Rect { w, h } => w as u16 * h as u16,
    }
}

fn level(c: i16) -> u8 {
    match c {
        LIMIT => 3,
        0..20 => 1,
        -40..0 => 0,
        _ => 2,
    }
}

fn kind(c: u8) -> u8 {
    match c {
        b'0'..b'9' => 1,
        b' ' | b'\t' => 2,
        _ => 0,
    }
}

fn pick(p: (u8, bool)) -> u8 {
    match p {
        (0, _) => 0,
        (n, true) => n,
        (_, false) => 1,
    }
}

fn make(n: u8) -> Shape {
    if n == 0 { Shape.Dot } else if n < 5 { Shape.Circle(n) } else { Shape.Rect { w: n, h: 2 } }
}

fn same(a: Shape, b: Shape) -> bool { area(a) == area(b) }
