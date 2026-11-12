// mote: check
// An in-place payload edit through match (docs/enums.md §5): iterating
// with &mut gives a &mut Shape.. per element, and a name a pattern binds
// to a payload field is the field itself, so `r += 1` and `w = h` change
// the array's bytes. A Point keeps two u8 fields; borrowing one is fine
// (alignment 1), and writing through the borrow edits the payload too.
// test/enums/run.sh runs it on the ATmega328P and the RP2040, where the
// q<32,32> fields sit at odd addresses and are read byte by byte.
enum Shape {
    Circle { r: q<32, 32> },
    Rect { w: q<32, 32>, h: q<32, 32> },
    Point { x: u8, y: u8 },
    Dot,
}

fn bump(c: &mut u8) {
    c = c +% 1
}

fn sum(xs: &[Shape..]) -> q<32, 32> {
    var t: q<32, 32> = 0
    for s in xs {
        match s {
            Shape.Circle { r } => {
                t += r
            }
            Shape.Rect { w, h } => {
                t += w + h
            }
            Shape.Point { x, y } => {}
            Shape.Dot => {}
        }
    }
    t
}

fn points(xs: &[Shape..]) -> u16 {
    var t: u16 = 0
    for s in xs {
        match s {
            Shape.Point { x, y } => {
                t += x as u16 * 10 + y as u16
            }
            _ => {}
        }
    }
    t
}

fn main() {
    var shapes: [Shape..; ..64] = [
        Shape.Dot,
        Shape.Circle { r: 2 },
        Shape.Point { x: 5, y: 6 },
        Shape.Rect { w: 3, h: 4 },
    ]
    assert(shapes.byte_len() == 1 + 9 + 3 + 17)
    assert(sum(&shapes) == 9)
    assert(points(&shapes) == 56)
    for s in &mut shapes {
        match s {
            Shape.Circle { r } => {
                r += 1
            }
            Shape.Rect { w, h } => {
                w = h + 6
            }
            Shape.Point { x, y } => {
                bump(&mut y)
                x = 0
            }
            Shape.Dot => {}
        }
    }
    assert(sum(&shapes) == 3 + 10 + 4)
    assert(points(&shapes) == 7)
    let b = shapes.to_bytes()
    assert(b[0] == 30)
    assert(b[1] == 3)
    assert(b[2] == 0)
    assert(b[7] == 3)
    assert(b[11] == 2)
    assert(b[12] == 0 && b[13] == 7)
    assert(b[14] == 1)
}
