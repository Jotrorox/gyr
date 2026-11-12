// mote: check
// A generic body would index and copy its parameter's values
// (docs/enums.md §1), so a generic parameter is never a variable mode.
enum Shape { Circle { r: u16 }, Dot }

fn count<T>(xs: &[T]) -> usize {
    xs.len()
}

fn main() {
    var shapes: [Shape..; ..16] = [Shape.Dot]
    // error@+1: a generic parameter cannot stand for the variable mode Shape..: write the function for Shape..
    let n = count(&shapes)
}
