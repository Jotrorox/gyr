// mote: check
// Where E.. may stand (docs/enums.md §1): a sequential array's element
// ([E..; ..N] anywhere, growing on a data stack, &[E..] a slice) and a
// reference's target (in an Option, a struct field, an index array).
enum Shape { Circle { r: u16 }, Rect { w: u16, h: u16 }, Dot }

struct Scene {
    shapes: [Shape..; ..32],
    picked: ?&Shape..,
}

fn count(xs: &[Shape..]) -> u8 {
    var n: u8 = 0
    for _ in xs {
        n += 1
    }
    n
}

fn pick(xs: &[Shape..]) -> ?&Shape.. {
    for s in xs {
        return Some(s)
    }
    None
}

fn main() {
    var scene = Scene { shapes: [], picked: None }
    _ = scene.shapes.push(Shape.Dot)
    var idx: [&Shape..; ..4] = []
    for s in &scene.shapes {
        _ = idx.push(s)
    }
    let n = count(&scene.shapes)
    let first: ?&Shape.. = pick(&scene.shapes)
}
