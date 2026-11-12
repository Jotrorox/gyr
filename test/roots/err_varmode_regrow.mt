// mote: check
// The shrink-and-regrow case (docs/enums.md §6, docs/roots.md §5): the
// array is the root, so a reference into it kept across clear() is ended
// there, conservatively, whatever it points at. Without the rule,
// 'first' would read the Rect pushed after the clear as a Circle.
enum Shape { Circle { r: u16 }, Rect { w: u16, h: u16 }, Dot }

fn radius(s: &Shape..) -> u16 {
    match s {
        Shape.Circle { r } => r,
        _ => 0,
    }
}

fn main() -> u16 {
    var shapes: [Shape..; ..32] = [Shape.Circle { r: 1 }]
    var idx: [&Shape..; ..4] = []
    for s in &shapes {
        _ = idx.push(s)
    }
    let first = idx[0]
    shapes.clear()
    _ = shapes.push(Shape.Rect { w: 2, h: 3 })
    // error@+1: 'first' is used after local 'shapes' was truncated on line 22
    radius(first)
}
