// mote: check
struct Point { x: i16, y: i16 }
fn f() -> Point {
    // error@+1: field 'x' is given twice
    Point { x: 1, y: 2, x: 3 }
}
