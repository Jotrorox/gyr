// mote: check
// Growth never moves memory (docs/enums.md §6, docs/stacks.md §2): a
// reference into a growing sequential array, and a payload field matched
// through it, stay valid across pushes; only clear() ends them.
enum Shape { Circle { r: u16 }, Dot }

fn main() {
    var shapes: [Shape..; >..] = [Shape.Circle { r: 1 }]
    var idx: [&mut Shape..; ..2] = []
    for s in &mut shapes {
        _ = idx.push(s)
    }
    let first = idx[0]
    for i in 0..100 {
        shapes.push(Shape.Dot)
    }
    match first {
        Shape.Circle { r } => {
            shapes.push(Shape.Circle { r: 2 })
            r = 7
        }
        Shape.Dot => {}
    }
}
