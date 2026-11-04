// mote: ir --after lower --verify
// In-place construction is an IR rule: a call returning a struct writes
// into the destination the caller names (its sret), so `let p = make()`
// passes the address of p's own slot, a struct literal's field takes a
// call's result at the field's address, and `return make()` passes the
// function's own sret. A struct argument is passed by address of a copy.
struct Point { x: i16, y: i16 }
struct Line { start: Point, end: Point, width: u8 }
struct Counter { n: u8 }

fn make(x: i16, y: i16) -> Point { Point { x: x, y: y } }
fn origin() -> Point { return make(0, 0) }

fn line(w: u8) -> Line {
    Line { start: origin(), end: make(3, 4), width: w }
}

fn length2(l: Line) -> i16 {
    let p = make(1, 2)
    let dx = l.end.x - l.start.x
    let dy = l.end.y - l.start.y
    dx * dx + dy * dy + p.x
}

fn bump(c: &mut Counter) { c.n +%= 1 }
fn get(c: &Counter) -> u8 { c.n }

fn count() -> u8 {
    var k = Counter { n: 0 }
    k.bump()
    k.bump()
    k.get()
}

fn moved(l: Line) -> Line {
    var m = l
    m.width = 9
    m.start = make(m.end.y, m.end.x)
    m
}

fn swap(p: (u8, u16)) -> (u16, u8) {
    let (a, b) = p
    (b, a)
}
