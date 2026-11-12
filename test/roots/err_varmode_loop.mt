// mote: check
// A loop over a sequential array holds a reference into it for the whole
// loop (docs/roots.md §5, T2): clearing it in the body is an error.
enum Shape { Circle { r: u16 }, Dot }

fn main() {
    var shapes: [Shape..; ..32] = [Shape.Circle { r: 1 }, Shape.Dot]
    // error@+1: the loop continues over local 'shapes' after it was truncated on line 10
    for s in &shapes {
        shapes.clear()
    }
}
