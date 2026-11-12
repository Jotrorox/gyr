// mote: check
// A name bound to a payload field holds the reference it was matched
// through (docs/enums.md §6): writing the field after the array was
// cleared is a use of a reference the clear ended.
enum Shape { Circle { r: u16 }, Dot }

fn main() {
    var shapes: [Shape..; >..<] = [Shape.Circle { r: 1 }]
    var idx: [&mut Shape..; ..4] = []
    for s in &mut shapes {
        _ = idx.push(s)
    }
    match idx[0] {
        Shape.Circle { r } => {
            shapes.clear()
            // error@+1: 'r' is used after local 'shapes' was truncated on line 15
            r = 5
        }
        Shape.Dot => {}
    }
}
