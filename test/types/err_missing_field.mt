// mote: check
struct Point { x: i16, y: i16 }
fn f() -> Point {
    // error@+1: missing field 'y' in Point
    Point { x: 1 }
}
